#include "dataio/FileDataIO.h"
#include "dataio/SSLSocketDataIO.h"

// keep these AFTER the MUSCLE includes, or Windows throws a fit
#include <openssl/bio.h>
#include <openssl/err.h>
#include <errno.h>
#include <openssl/ssl.h>

namespace muscle {

#define CAST_SSL ((SSL*)_ssl)
#define CAST_CTX ((SSL_CTX*)_ctx)

// Returns false if AES would be calculated in software.  That is much slower than ChaCha20.
static bool HasFastAES()
{
#if defined(__i386__) || defined(__x86_64__)
   return (__builtin_cpu_supports("aes") != 0);
#elif defined(__aarch64__)
   return true;
#else
   return false;
#endif
}

SSLSocketDataIO :: SSLSocketDataIO(const ConstSocketRef & sockfd, bool blocking, bool accept) : TCPSocketDataIO(sockfd, blocking), _sslState(0), _forceReadReady(false), _unfinishedWriteSize(0), _writtenAhead(0), _peerCheck(NULL), _peerCheckCookie(NULL), _ctx(NULL), _ssl(NULL)
{
   bool ok = false;
   ConstSocketRef tempSocket;  // yes, it's intentional that this socket will be closed as soon as we live this scope
   if (CreateConnectedSocketPair(tempSocket, _alwaysReadableSocket) == B_NO_ERROR)
   {
      _ctx = SSL_CTX_new(TLS_method());  // OpenSSL 1.1+/3.x: SSLv3_method() was removed; TLS_method() negotiates the best available TLS version
      if (_ctx)
      {
         if (!blocking) SSL_CTX_set_mode(CAST_CTX, SSL_MODE_ENABLE_PARTIAL_WRITE);
         (void) SSL_CTX_set_min_proto_version(CAST_CTX, TLS1_2_VERSION);

         // Use ChaCha20 if one of the two sides can't do AES fast:  Then it is the first choice of the
         // client, that a server follows for this cipher only, or of the server.
         (void) SSL_CTX_set_ciphersuites(CAST_CTX, HasFastAES() ? "TLS_AES_128_GCM_SHA256:TLS_AES_256_GCM_SHA384:TLS_CHACHA20_POLY1305_SHA256"
                                                                : "TLS_CHACHA20_POLY1305_SHA256:TLS_AES_128_GCM_SHA256:TLS_AES_256_GCM_SHA384");
         (void) SSL_CTX_set_options(CAST_CTX, SSL_OP_CIPHER_SERVER_PREFERENCE|SSL_OP_PRIORITIZE_CHACHA);

         _ssl = SSL_new(CAST_CTX);
         if (_ssl)
         {
            BIO * sbio = BIO_new_socket(sockfd.GetFileDescriptor(), BIO_NOCLOSE);
            if (sbio)
            {
               BIO_set_nbio(sbio, !blocking);
               SSL_set_bio(CAST_SSL, sbio, sbio);

               if (accept) SSL_set_accept_state(CAST_SSL);
                      else SSL_set_connect_state(CAST_SSL);

               ERR_print_errors_fp(stderr);

               ok = true;
            }
            else LogTime(MUSCLE_LOG_ERROR, "SSLSocketDataIO:  BIO_new_socket() failed!\n");
         }
         else LogTime(MUSCLE_LOG_ERROR, "SSLSocketDataIO:  SSL_new() failed!\n");
      }
      else LogTime(MUSCLE_LOG_ERROR, "SSLSocketDataIO:  SSL_CTX_new() failed!\n");
   }
   else LogTime(MUSCLE_LOG_ERROR, "SSLSocketDataIO:  Error setting up dummy socket pair!\n");

   if (ok == false) Shutdown();  // might as well clean up now
}

SSLSocketDataIO :: ~SSLSocketDataIO() 
{
   Shutdown();
}

void SSLSocketDataIO :: Shutdown() 
{
   if (_ssl)  {SSL_shutdown(CAST_SSL); SSL_free(CAST_SSL); _ssl = NULL;}
   if (_ctx)  {SSL_CTX_free(CAST_CTX); _ctx = NULL;}
   TCPSocketDataIO::Shutdown();
}

status_t SSLSocketDataIO :: SetPrivateKey(const char * path) 
{
   return ((_ssl)&&(SSL_use_PrivateKey_file(CAST_SSL, path, SSL_FILETYPE_PEM) == 1)) ? B_NO_ERROR : B_ERROR;
}

status_t SSLSocketDataIO :: SetPrivateKey(const uint8 * bytes, uint32 numBytes)
{
   if (_ssl == NULL) return B_ERROR;

   status_t ret = B_ERROR;

   BIO * in = BIO_new_mem_buf((void *)bytes, numBytes);
   if (in)
   {
      EVP_PKEY * pkey = PEM_read_bio_PrivateKey(in, NULL, NULL, NULL);
      if (pkey)
      {
         if (SSL_use_PrivateKey(CAST_SSL, pkey) == 1) ret = B_NO_ERROR;
         EVP_PKEY_free(pkey);
      }
      BIO_free(in);
   }
   return ret;
}

status_t SSLSocketDataIO :: SetPublicKeyCertificate(const char * path) 
{
   if (_ssl == NULL) return B_ERROR;

   FileDataIO fdio(fopen(path, "rb"));
   if (fdio.GetFile() == NULL) return B_ERROR;

   ByteBufferRef buf = GetByteBufferFromPool((uint32)fdio.GetLength());
   return ((buf())&&(fdio.ReadFully(buf()->GetBuffer(), buf()->GetNumBytes()) == buf()->GetNumBytes())) ? SetPublicKeyCertificate(buf) : B_ERROR;
}

status_t SSLSocketDataIO :: SetPublicKeyCertificate(const uint8 * bytes, uint32 numBytes)
{       
   return _ssl ? SetPublicKeyCertificate(GetByteBufferFromPool(numBytes, bytes)) : B_ERROR;
}

status_t SSLSocketDataIO :: SetPublicKeyCertificate(const ConstByteBufferRef & buf)
{
   if (buf() == NULL) return B_ERROR;

   status_t ret = B_ERROR;

   BIO * in = BIO_new_mem_buf((void *)buf()->GetBuffer(), buf()->GetNumBytes());
   if (in)
   {
      X509 * x509Cert = PEM_read_bio_X509(in, NULL, NULL, NULL);
      if (x509Cert)
      {
         if (SSL_use_certificate(CAST_SSL, x509Cert) == 1) 
         {
            _publicKey = buf;
            ret = B_NO_ERROR;
         }
         X509_free(x509Cert);
      }
      BIO_free(in);
   }
   return ret;
}

int SSLSocketDataIO :: VerifyCallback(void * storeContext, void * cookie)
{
   const SSLSocketDataIO * me = static_cast<const SSLSocketDataIO *>(cookie);
   X509 * cert = X509_STORE_CTX_get0_cert(static_cast<X509_STORE_CTX *>(storeContext));
   return ((cert)&&(me->_peerCheck(me->_peerCheckCookie, cert))) ? 1 : 0;
}

status_t SSLSocketDataIO :: SetPeerCertificateCheck(PeerCertificateCheck check, void * cookie)
{
   if ((_ssl == NULL)||(check == NULL)) return B_ERROR;

   _peerCheck       = check;
   _peerCheckCookie = cookie;
   SSL_CTX_set_cert_verify_callback(CAST_CTX, [](X509_STORE_CTX * storeContext, void * arg) {return VerifyCallback(storeContext, arg);}, this);
   SSL_set_verify(CAST_SSL, SSL_VERIFY_PEER, NULL);
   return B_NO_ERROR;
}

int32 SSLSocketDataIO :: Read(void *buffer, uint32 size) 
{
   if (_ssl == NULL) return -1;

   ERR_clear_error();  // or SSL_get_error() might tell us about an older problem
   errno = 0;
   int32 bytes = SSL_read(CAST_SSL, buffer, size);
   if ((bytes < 0)&&(errno == ENOTCONN)) return -1;  // OpenSSL would try this again and again
        if (bytes > 0) _sslState &= ~(SSL_STATE_READ_WANTS_READABLE_SOCKET | SSL_STATE_READ_WANTS_WRITEABLE_SOCKET);
   else if (bytes == 0) return -1;  // connection was terminated
   else
   {
      int err = SSL_get_error(CAST_SSL, bytes);
      if (err == SSL_ERROR_WANT_WRITE)
      {
         // We have to wait until our socket is writeable, and then repeat our SSL_read() call.
         _sslState &= ~SSL_STATE_READ_WANTS_READABLE_SOCKET;
         _sslState |=  SSL_STATE_READ_WANTS_WRITEABLE_SOCKET;
         bytes = 0;
      }
      else if (err == SSL_ERROR_WANT_READ) 
      {
         // We have to wait until our socket is readable, and then repeat our SSL_read() call.
         _sslState |=  SSL_STATE_READ_WANTS_READABLE_SOCKET;
         _sslState &= ~SSL_STATE_READ_WANTS_WRITEABLE_SOCKET;
         bytes = 0;
      }
      else
      {
         fprintf(stderr, "SSL_read() ERROR:  ");
         ERR_print_errors_fp(stderr);
      }
   }
   return bytes;
}

int32 SSLSocketDataIO :: Write(const void *buffer, uint32 size) 
{
   if (_ssl == NULL) return -1;

   if (size == 0) return 0;

   if (_writtenAhead > 0)
   {
      // These have been sent already
      const uint32 ret = muscleMin(size, _writtenAhead);
      _writtenAhead -= ret;
      return ret;
   }

   if (_unfinishedWriteSize == 0)
   {
      _unfinishedWriteSize = muscleMin(size, (uint32)MAX_WRITE_SIZE);
      memcpy(_unfinishedWrite, buffer, _unfinishedWriteSize);
   }

   ERR_clear_error();
   errno = 0;
   int32 bytes = SSL_write(CAST_SSL, _unfinishedWrite, _unfinishedWriteSize);
   if ((bytes < 0)&&(errno == ENOTCONN)) return -1;  // OpenSSL would try this again and again
   if (bytes > 0)
   {
      _sslState &= ~(SSL_STATE_WRITE_WANTS_READABLE_SOCKET | SSL_STATE_WRITE_WANTS_WRITEABLE_SOCKET);

      const uint32 written = bytes;
      _unfinishedWriteSize -= written;
      if (_unfinishedWriteSize > 0) memmove(_unfinishedWrite, _unfinishedWrite+written, _unfinishedWriteSize);
      if (written > size)
      {
         _writtenAhead = written-size;
         bytes = size;
      }
   }
   else if (bytes == 0) return -1;  // connection was terminated
   else
   {
      int err = SSL_get_error(CAST_SSL, bytes);
      if (err == SSL_ERROR_WANT_READ)
      {
         // We have to wait until our socket is readable, and then repeat our SSL_write() call.
         _sslState |=  SSL_STATE_WRITE_WANTS_READABLE_SOCKET;
         _sslState &= ~SSL_STATE_WRITE_WANTS_WRITEABLE_SOCKET;
         bytes = 0;
      }
      else if (err == SSL_ERROR_WANT_WRITE)
      {
         // We have to wait until our socket is writeable, and then repeat our SSL_write() call.
         _sslState &= ~SSL_STATE_WRITE_WANTS_READABLE_SOCKET;
         _sslState |=  SSL_STATE_WRITE_WANTS_WRITEABLE_SOCKET;
         bytes = 0;
      }
      else 
      {
         fprintf(stderr,"SSL_write() ERROR!");
         ERR_print_errors_fp(stderr);
      }
   }
   return bytes;
}

const ConstSocketRef & SSLSocketDataIO :: GetReadSelectSocket() const 
{
   return ((_forceReadReady)||((_ssl)&&(SSL_pending(CAST_SSL)>0))) ? _alwaysReadableSocket : TCPSocketDataIO::GetReadSelectSocket();
}

}; // end namespace muscle
