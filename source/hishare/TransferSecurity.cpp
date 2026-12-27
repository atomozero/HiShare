#include "TransferSecurity.h"

#include "iogateway/MessageIOGateway.h"

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <unistd.h>

#ifdef MUSCLE_ENABLE_SSL
# include "dataio/SSLSocketDataIO.h"
# include "iogateway/SSLSocketAdapterGateway.h"
# include <openssl/evp.h>
# include <openssl/pem.h>
# include <openssl/ssl.h>
# include <openssl/x509.h>
#endif

namespace beshare {

using namespace muscle;

#define FINGERPRINT_LENGTH 64   // SHA-256, as hexadecimal digits

static String _fingerprint;

const String & GetTransferKeyFingerprint()
{
   return _fingerprint;
}

bool IsTransferKeyFingerprint(const String & fingerprint)
{
   if (fingerprint.Length() != FINGERPRINT_LENGTH) return false;
   for (uint32 i=0; i<FINGERPRINT_LENGTH; i++)
   {
      const char c = fingerprint[i];
      if (((c < '0')||(c > '9'))&&((c < 'a')||(c > 'f'))) return false;
   }
   return true;
}

enum {FIRST_BYTES_INCOMPLETE, FIRST_BYTES_PLAIN, FIRST_BYTES_TLS};

// Returns what kind of connection starts with the given bytes
static int CheckFirstBytes(const uint8 * b, size_t numBytes)
{
   // A MUSCLE message starts with its size and the encoding ('Enc0' to 'Enc9'), both little-endian,
   // so there is a 'c' where a TLS connection says that it starts with a ClientHello (1).
   if ((numBytes > 0)&&(b[0] != 22)) return FIRST_BYTES_PLAIN;
   if ((numBytes > 1)&&(b[1] != 3))  return FIRST_BYTES_PLAIN;
   if (numBytes < 6) return FIRST_BYTES_INCOMPLETE;
   return (b[5] == 1) ? FIRST_BYTES_TLS : FIRST_BYTES_PLAIN;
}

#ifdef MUSCLE_ENABLE_SSL

// Our private key and certificate, as PEM text.  Not kept in ByteBufferRefs, as these
// may not outlive MUSCLE's object pools.
static String _privateKeyPEM;
static String _certificatePEM;

static String BIOToString(BIO * bio)
{
   char * data = NULL;
   const long len = BIO_get_mem_data(bio, &data);
   String ret;
   if ((data)&&(len > 0)) ret.SetCstr(data, (uint32)len);
   return ret;
}

static String GetFingerprint(const X509 * cert)
{
   unsigned char digest[EVP_MAX_MD_SIZE];
   unsigned int len = 0;
   String ret;
   if ((cert == NULL)||(X509_digest(cert, EVP_sha256(), digest, &len) != 1)||(len*2 != FINGERPRINT_LENGTH)) return ret;
   for (unsigned int i=0; i<len; i++)
   {
      char hex[3];
      snprintf(hex, sizeof(hex), "%02x", digest[i]);
      ret += hex;
   }
   return ret;
}

static X509 * MakeCertificate(EVP_PKEY * key)
{
   X509 * cert = X509_new();
   if (cert == NULL) return NULL;

   // The other side only looks at the fingerprint, so what is in here doesn't matter.
   X509_NAME * name = X509_get_subject_name(cert);
   if ((X509_set_version(cert, 2) == 1)&&
       (ASN1_INTEGER_set(X509_get_serialNumber(cert), 1) == 1)&&
       (ASN1_TIME_set_string(X509_getm_notBefore(cert), "20000101000000Z") == 1)&&
       (ASN1_TIME_set_string(X509_getm_notAfter(cert), "99991231235959Z") == 1)&&
       (X509_NAME_add_entry_by_txt(name, "CN", MBSTRING_ASC, (const unsigned char *)"HiShare", -1, -1, 0) == 1)&&
       (X509_set_issuer_name(cert, name) == 1)&&
       (X509_set_pubkey(cert, key) == 1)&&
       (X509_sign(cert, key, EVP_sha256()) > 0)) return cert;

   X509_free(cert);
   return NULL;
}

static bool ReadKeyFile(const char * path, EVP_PKEY *& key, X509 *& cert)
{
   FILE * f = fopen(path, "r");
   if (f == NULL) return false;

   key  = PEM_read_PrivateKey(f, NULL, NULL, NULL);
   cert = key ? PEM_read_X509(f, NULL, NULL, NULL) : NULL;
   fclose(f);
   return ((key)&&(cert)&&(X509_check_private_key(cert, key) == 1));
}

static bool WriteKeyFile(const char * path, EVP_PKEY * key, X509 * cert)
{
   // Nobody else may read this, not even for a moment
   const String tempPath = String(path)+".new";
   (void) unlink(tempPath());
   const int fd = open(tempPath(), O_WRONLY|O_CREAT|O_EXCL, S_IRUSR|S_IWUSR);
   if (fd < 0) return false;

   FILE * f = fdopen(fd, "w");
   if (f == NULL)
   {
      close(fd);
      return false;
   }
   bool ok = ((PEM_write_PrivateKey(f, key, NULL, NULL, 0, NULL, NULL) == 1)&&(PEM_write_X509(f, cert) == 1));
   if (fclose(f) != 0) ok = false;
   if ((ok)&&(rename(tempPath(), path) == 0)) return true;
   (void) unlink(tempPath());
   return false;
}

status_t InitTransferKey(const char * path)
{
   EVP_PKEY * key = NULL;
   X509 * cert = NULL;
   if (ReadKeyFile(path, key, cert) == false)
   {
      EVP_PKEY_free(key);
      X509_free(cert);
      key  = EVP_EC_gen("P-256");
      cert = key ? MakeCertificate(key) : NULL;

      // If it can't be saved we still use it; then there will be another one the next time.
      if ((cert)&&(WriteKeyFile(path, key, cert) == false)) LogTime(MUSCLE_LOG_ERROR, "Couldn't save the key for encrypted transfers to %s\n", path);
   }

   status_t ret = B_ERROR;
   if ((key)&&(cert))
   {
      BIO * keyBIO  = BIO_new(BIO_s_mem());
      BIO * certBIO = BIO_new(BIO_s_mem());
      if ((keyBIO)&&(certBIO)&&
          (PEM_write_bio_PrivateKey(keyBIO, key, NULL, NULL, 0, NULL, NULL) == 1)&&
          (PEM_write_bio_X509(certBIO, cert) == 1))
      {
         _privateKeyPEM  = BIOToString(keyBIO);
         _certificatePEM = BIOToString(certBIO);
         _fingerprint    = GetFingerprint(cert);
         if (_fingerprint.HasChars()) ret = B_NO_ERROR;
      }
      BIO_free(keyBIO);
      BIO_free(certBIO);
   }
   EVP_PKEY_free(key);
   X509_free(cert);
   return ret;
}

// The sender's side of a connection
class SendingDataIO : public SSLSocketDataIO
{
public:
   SendingDataIO(const ConstSocketRef & socket, bool requireEncryption, const TransferSecurityStateRef & state)
      : SSLSocketDataIO(socket, false, true)
      , _requireEncryption(requireEncryption)
      , _state(state)
      , _mode(TransferSecurityState::UNKNOWN)
   {
      if ((SetPublicKeyCertificate((const uint8 *)_certificatePEM(), _certificatePEM.Length()) != B_NO_ERROR)||
          (SetPrivateKey((const uint8 *)_privateKeyPEM(), _privateKeyPEM.Length()) != B_NO_ERROR)) SetMode(TransferSecurityState::REFUSED);
   }

   // We have to wait for the peer's first bytes before we may send anything
   bool IsDecided() const {return (_mode != TransferSecurityState::UNKNOWN);}

   virtual int32 Read(void * buffer, uint32 size)
   {
      if (IsDecided() == false)
      {
         const int32 ret = Decide();
         if (ret <= 0) return ret;
      }
      switch(_mode)
      {
         case TransferSecurityState::ENCRYPTED: return SSLSocketDataIO::Read(buffer, size);
         case TransferSecurityState::PLAIN:     return TCPSocketDataIO::Read(buffer, size);
         default:                               return -1;
      }
   }

   virtual int32 Write(const void * buffer, uint32 size)
   {
      switch(_mode)
      {
         case TransferSecurityState::UNKNOWN:   return 0;
         case TransferSecurityState::ENCRYPTED: return SSLSocketDataIO::Write(buffer, size);
         case TransferSecurityState::PLAIN:     return TCPSocketDataIO::Write(buffer, size);
         default:                               return -1;
      }
   }

private:
   void SetMode(int32 mode)
   {
      _mode = mode;
      if (_state()) _state()->Set(mode);
   }

   // Returns 1 when we know what the peer uses, 0 if there isn't enough data yet, or -1 if he's gone.
   int32 Decide()
   {
      uint8 b[6];
      const ssize_t numBytes = recv(GetReadSelectSocket().GetFileDescriptor(), b, sizeof(b), MSG_PEEK);
      if (numBytes == 0) return -1;
      if (numBytes < 0) return ((errno == EWOULDBLOCK)||(errno == EAGAIN)||(errno == EINTR)) ? 0 : -1;

      const int kind = CheckFirstBytes(b, numBytes);
      if (kind == FIRST_BYTES_INCOMPLETE)
      {
         snooze(20000);  // as long as there is something to read we are called again at once
         return 0;
      }
      SetMode((kind == FIRST_BYTES_TLS) ? TransferSecurityState::ENCRYPTED : (_requireEncryption ? TransferSecurityState::REFUSED : TransferSecurityState::PLAIN));
      return 1;
   }

   const bool _requireEncryption;
   TransferSecurityStateRef _state;
   int32 _mode;
};

class SendingGateway : public SSLSocketAdapterGateway
{
public:
   SendingGateway(const AbstractMessageIOGatewayRef & slave) : SSLSocketAdapterGateway(slave) {/* empty */}

   virtual bool HasBytesToOutput() const
   {
      const SendingDataIO * io = dynamic_cast<const SendingDataIO *>(GetDataIO()());
      return (((io == NULL)||(io->IsDecided()))&&(SSLSocketAdapterGateway::HasBytesToOutput()));
   }
};

class SendingSession : public ThreadWorkerSession
{
public:
   SendingSession(bool requireEncryption, const TransferSecurityStateRef & state) : _requireEncryption(requireEncryption), _state(state) {/* empty */}

   virtual DataIORef CreateDataIO(const ConstSocketRef & socket) {return DataIORef(new SendingDataIO(socket, _requireEncryption, _state));}
   virtual AbstractMessageIOGatewayRef CreateGateway() {return AbstractMessageIOGatewayRef(new SendingGateway(ThreadWorkerSession::CreateGateway()));}

private:
   const bool _requireEncryption;
   TransferSecurityStateRef _state;
};

// The receiver's side of a connection
class ReceivingDataIO : public SSLSocketDataIO
{
public:
   ReceivingDataIO(const ConstSocketRef & socket, const String & fingerprint, const TransferSecurityStateRef & state)
      : SSLSocketDataIO(socket, false, false)
      , _fingerprint(fingerprint)
      , _state(state)
   {
      _ready = (SetPeerCertificateCheck(CheckCertificate, this) == B_NO_ERROR);
   }

   virtual int32 Read(void * buffer, uint32 size) {return _ready ? SSLSocketDataIO::Read(buffer, size) : -1;}
   virtual int32 Write(const void * buffer, uint32 size) {return _ready ? SSLSocketDataIO::Write(buffer, size) : -1;}

private:
   static bool CheckCertificate(void * cookie, void * x509)
   {
      ReceivingDataIO * me = (ReceivingDataIO *) cookie;
      const bool ok = ((me->_fingerprint.HasChars())&&(GetFingerprint((const X509 *)x509) == me->_fingerprint));
      if (me->_state()) me->_state()->Set(ok ? TransferSecurityState::ENCRYPTED : TransferSecurityState::REFUSED);
      return ok;
   }

   const String _fingerprint;
   TransferSecurityStateRef _state;
   bool _ready;
};

class ReceivingSession : public ThreadWorkerSession
{
public:
   ReceivingSession(const String & fingerprint, const TransferSecurityStateRef & state) : _fingerprint(fingerprint), _state(state) {/* empty */}

   virtual DataIORef CreateDataIO(const ConstSocketRef & socket) {return DataIORef(new ReceivingDataIO(socket, _fingerprint, _state));}
   virtual AbstractMessageIOGatewayRef CreateGateway() {return AbstractMessageIOGatewayRef(new SSLSocketAdapterGateway(ThreadWorkerSession::CreateGateway()));}

private:
   const String _fingerprint;
   TransferSecurityStateRef _state;
};

#else

status_t InitTransferKey(const char *) {return B_ERROR;}

#endif

// What the thread of SendAndHangUp() needs.  It may still be running when the program quits,
// so there is nothing of MUSCLE in here, nor does the thread use anything of it.
struct FarewellInfo
{
   int fd;
   uint8 * bytes;
   size_t numBytes;
#ifdef MUSCLE_ENABLE_SSL
   SSL_CTX * ctx;
#endif
};

static int32 FarewellThread(void * arg)
{
   FarewellInfo * info = (FarewellInfo *) arg;

   // Never wait for more than a few seconds
   const struct timeval timeout = {3, 0};
   (void) setsockopt(info->fd, SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof(timeout));
   (void) setsockopt(info->fd, SOL_SOCKET, SO_SNDTIMEO, &timeout, sizeof(timeout));
   const int flags = fcntl(info->fd, F_GETFL);
   if (flags >= 0) (void) fcntl(info->fd, F_SETFL, flags & ~O_NONBLOCK);

   int kind = FIRST_BYTES_INCOMPLETE;
   for (int i=0; ((i < 30)&&(kind == FIRST_BYTES_INCOMPLETE)); i++)
   {
      uint8 b[6];
      const ssize_t numBytes = recv(info->fd, b, sizeof(b), MSG_PEEK);
      if (numBytes <= 0) break;
      kind = CheckFirstBytes(b, numBytes);
      if (kind == FIRST_BYTES_INCOMPLETE) snooze(100000);
   }

   if (kind == FIRST_BYTES_PLAIN) (void) send(info->fd, info->bytes, info->numBytes, 0);
#ifdef MUSCLE_ENABLE_SSL
   if ((kind == FIRST_BYTES_TLS)&&(info->ctx))
   {
      SSL * ssl = SSL_new(info->ctx);
      if (ssl)
      {
         if ((SSL_set_fd(ssl, info->fd) == 1)&&(SSL_accept(ssl) == 1)&&(SSL_write(ssl, info->bytes, info->numBytes) > 0)) (void) SSL_shutdown(ssl);
         SSL_free(ssl);
      }
   }
   SSL_CTX_free(info->ctx);
#endif

   // If we closed the connection before the peer's data was read, he might never see our message
   (void) shutdown(info->fd, SHUT_WR);
   char buf[1024];
   for (int i=0; i<64; i++) if (recv(info->fd, buf, sizeof(buf), 0) <= 0) break;

   close(info->fd);
   free(info->bytes);
   delete info;
   return 0;
}

#ifdef MUSCLE_ENABLE_SSL
static SSL_CTX * MakeServerContext()
{
   SSL_CTX * ctx = SSL_CTX_new(TLS_server_method());
   BIO * keyBIO  = BIO_new_mem_buf(_privateKeyPEM(), _privateKeyPEM.Length());
   BIO * certBIO = BIO_new_mem_buf(_certificatePEM(), _certificatePEM.Length());
   EVP_PKEY * key = keyBIO ? PEM_read_bio_PrivateKey(keyBIO, NULL, NULL, NULL) : NULL;
   X509 * cert = certBIO ? PEM_read_bio_X509(certBIO, NULL, NULL, NULL) : NULL;
   const bool ok = ((ctx)&&(key)&&(cert)&&(SSL_CTX_use_certificate(ctx, cert) == 1)&&(SSL_CTX_use_PrivateKey(ctx, key) == 1)&&
                    (SSL_CTX_set_min_proto_version(ctx, TLS1_2_VERSION) == 1));
   X509_free(cert);
   EVP_PKEY_free(key);
   BIO_free(certBIO);
   BIO_free(keyBIO);
   if (ok) return ctx;
   SSL_CTX_free(ctx);
   return NULL;
}
#endif

void SendAndHangUp(const ConstSocketRef & socket, const Message & msg)
{
   const uint32 bodySize = msg.FlattenedSize();
   const uint32 header[2] = {B_HOST_TO_LENDIAN_INT32(bodySize), B_HOST_TO_LENDIAN_INT32(MUSCLE_MESSAGE_ENCODING_DEFAULT)};

   FarewellInfo * info = new FarewellInfo;
   info->numBytes = sizeof(header)+bodySize;
   info->bytes    = (uint8 *) malloc(info->numBytes);
   info->fd       = dup(socket.GetFileDescriptor());
#ifdef MUSCLE_ENABLE_SSL
   info->ctx      = MakeServerContext();
#endif
   if ((info->bytes)&&(info->fd >= 0))
   {
      memcpy(info->bytes, header, sizeof(header));
      msg.Flatten(info->bytes+sizeof(header));
      const thread_id thread = spawn_thread(FarewellThread, "say goodbye", B_NORMAL_PRIORITY, info);
      if ((thread >= 0)&&(resume_thread(thread) == B_OK)) return;
      if (thread >= 0) (void) kill_thread(thread);
   }

#ifdef MUSCLE_ENABLE_SSL
   SSL_CTX_free(info->ctx);
#endif
   if (info->fd >= 0) close(info->fd);
   free(info->bytes);
   delete info;
}

ThreadWorkerSessionRef CreateSendingSession(bool requireEncryption, const TransferSecurityStateRef & state)
{
#ifdef MUSCLE_ENABLE_SSL
   if (_fingerprint.HasChars()) return ThreadWorkerSessionRef(new SendingSession(requireEncryption, state));
#else
   (void) requireEncryption;
#endif
   if (state()) state()->Set(TransferSecurityState::PLAIN);
   return ThreadWorkerSessionRef(new ThreadWorkerSession);
}

ThreadWorkerSessionRef CreateReceivingSession(const String & fingerprint, const TransferSecurityStateRef & state)
{
#ifdef MUSCLE_ENABLE_SSL
   if (fingerprint.HasChars()) return ThreadWorkerSessionRef(new ReceivingSession(fingerprint, state));
#else
   (void) fingerprint;
#endif
   if (state()) state()->Set(TransferSecurityState::PLAIN);
   return ThreadWorkerSessionRef(new ThreadWorkerSession);
}

class ReceivingSessionFactory : public ThreadWorkerSessionFactory
{
public:
   ReceivingSessionFactory(const String & fingerprint, const TransferSecurityStateRef & state) : _fingerprint(fingerprint), _state(state) {/* empty */}

   virtual ThreadWorkerSessionRef CreateThreadWorkerSession(const String &, const IPAddressAndPort &) {return CreateReceivingSession(_fingerprint, _state);}

private:
   const String _fingerprint;
   TransferSecurityStateRef _state;
};

ThreadWorkerSessionFactoryRef CreateReceivingSessionFactory(const String & fingerprint, const TransferSecurityStateRef & state)
{
   return ThreadWorkerSessionFactoryRef(new ReceivingSessionFactory(fingerprint, state));
}

};  // end namespace beshare
