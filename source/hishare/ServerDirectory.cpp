#include "ServerDirectory.h"

#include <FindDirectory.h>
#include <Message.h>
#include <Path.h>

#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <netdb.h>
#include <netinet/in.h>
#include <poll.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

#include "iogateway/MessageIOGateway.h"
#include "message/Message.h"
#include "reflector/StorageReflectConstants.h"
#include "util/ByteBuffer.h"
#include "util/StringTokenizer.h"
#include "ShareConstants.h"

#ifdef MUSCLE_ENABLE_SSL
# include <openssl/ssl.h>
# include <openssl/x509v3.h>
#endif

namespace beshare {

using namespace muscle;

#define MAX_SERVER_NAME_LENGTH 100
#define SERVER_TIMEOUT         ((bigtime_t)10*1000*1000)   // for everything we do with one server
#define MAX_SERVER_LIST_SIZE   (64*1024)
#define MAX_LISTED_SERVERS     200

static int32 _threadCount = 0;
static int32 _stopThreads = 0;

// Splits "host:port" up.  Returns false if the port isn't a port.
static bool SplitServerName(const String & name, String & host, uint16 & port)
{
   port = DEFAULT_SERVER_PORT;
   const int32 colon = name.IndexOf(':');
   if (colon < 0) {host = name; return true;}

   host = name.Substring(0, colon);
   const String p = name.Substring(colon+1);
   if ((p.Length() == 0)||(p.Length() > 5)) return false;
   for (uint32 i=0; i<p.Length(); i++) if ((p[i] < '0')||(p[i] > '9')) return false;
   const int n = atoi(p());
   port = (uint16) n;
   return ((n > 0)&&(n <= 65535));
}

bool IsServerNameValid(const String & name)
{
   String host;
   uint16 port;
   if ((name.Length() > MAX_SERVER_NAME_LENGTH)||(SplitServerName(name, host, port) == false)) return false;

   bool allNumbers = true;
   uint32 numDots = 0;
   char prev = '.';   // so that the first character can't be a dot or a dash
   for (uint32 i=0; i<host.Length(); i++)
   {
      const char c = host[i];
      const bool isDigit  = ((c >= '0')&&(c <= '9'));
      const bool isLetter = (((c >= 'a')&&(c <= 'z'))||((c >= 'A')&&(c <= 'Z')));
      if (c == '.')
      {
         if ((prev == '.')||(prev == '-')) return false;
         numDots++;
      }
      else if (c == '-')
      {
         if (prev == '.') return false;
      }
      else if ((isDigit == false)&&(isLetter == false)) return false;
      if ((c != '.')&&(isDigit == false)) allNumbers = false;
      prev = c;
   }
   if ((numDots == 0)||(prev == '.')||(prev == '-')) return false;

   // Something like "1.2.3" or "1.2.3.400" is neither an address nor the name of a host
   struct in_addr addr;
   return ((allNumbers == false)||(inet_pton(AF_INET, host(), &addr) == 1));
}

// (ip) is in host byte order
static bool IsPublicAddress(uint32 ip)
{
   const uint32 a = (ip>>24)&0xFF, b = (ip>>16)&0xFF, c = (ip>>8)&0xFF;
   if ((a == 0)||(a == 10)||(a == 127)||(a >= 224)) return false;   // this network, private, loopback, multicast and reserved
   if ((a == 100)&&(b >= 64)&&(b <= 127))  return false;   // shared by the customers of a provider
   if ((a == 169)&&(b == 254))             return false;   // link-local
   if ((a == 172)&&(b >= 16)&&(b <= 31))   return false;   // private
   if ((a == 192)&&(b == 168))             return false;   // private
   if ((a == 192)&&(b == 0)&&((c == 0)||(c == 2))) return false;   // for protocols, for examples
   if ((a == 198)&&((b == 18)||(b == 19))) return false;   // for benchmarks
   if ((a == 198)&&(b == 51)&&(c == 100))  return false;   // for examples
   if ((a == 203)&&(b == 0)&&(c == 113))   return false;   // for examples
   return true;
}

bool MayBePublicServer(const String & name)
{
   String host;
   uint16 port;
   if (SplitServerName(name, host, port) == false) return false;

   struct in_addr addr;
   return (inet_pton(AF_INET, host(), &addr) != 1)||(IsPublicAddress(ntohl(addr.s_addr)));
}

// Waits until the socket is ready.  Returns false if that takes too long, or if we have to stop.
static bool WaitForSocket(int fd, short events, bigtime_t deadline)
{
   while((atomic_get(&_stopThreads) == 0)&&(system_time() < deadline))
   {
      struct pollfd p; p.fd = fd; p.events = events; p.revents = 0;
      const int r = poll(&p, 1, 200);   // not longer, so that we notice when we have to stop
      if (r > 0) return true;
      if ((r < 0)&&(errno != EINTR)) return false;
   }
   return false;
}

// Returns a connected, non-blocking socket, or -1.  (result) is set to why it didn't work.
static int ConnectToServer(const String & host, uint16 port, bool onlyPublic, bigtime_t deadline, int32 & result)
{
   result = SERVER_CHECK_NO_ANSWER;

   char portStr[8];
   snprintf(portStr, sizeof(portStr), "%u", port);
   struct addrinfo hints; memset(&hints, 0, sizeof(hints));
   hints.ai_family = AF_INET; hints.ai_socktype = SOCK_STREAM;
   struct addrinfo * res = NULL;
   if ((getaddrinfo(host(), portStr, &hints, &res) != 0)||(res == NULL)) return -1;

   struct sockaddr_in addr;
   memcpy(&addr, res->ai_addr, sizeof(addr));
   freeaddrinfo(res);

   // Checked here, for the address that we really connect to
   if ((onlyPublic)&&(IsPublicAddress(ntohl(addr.sin_addr.s_addr)) == false))
   {
      result = SERVER_CHECK_NOT_PUBLIC;
      return -1;
   }

   const int fd = socket(AF_INET, SOCK_STREAM, 0);
   if (fd < 0) return -1;
   if (fcntl(fd, F_SETFL, O_NONBLOCK) == 0)
   {
      int err = 0;
      socklen_t len = sizeof(err);
      if ((connect(fd, (struct sockaddr *)&addr, sizeof(addr)) == 0)||
          (((errno == EINPROGRESS)||(errno == EINTR))&&(WaitForSocket(fd, POLLOUT, deadline))&&
           (getsockopt(fd, SOL_SOCKET, SO_ERROR, &err, &len) == 0)&&(err == 0))) return fd;
   }
   close(fd);
   return -1;
}

static bool SendAll(int fd, const uint8 * data, size_t numBytes, bigtime_t deadline)
{
   while(numBytes > 0)
   {
      if (WaitForSocket(fd, POLLOUT, deadline) == false) return false;
      const ssize_t n = send(fd, data, numBytes, 0);
      if (n > 0) {data += n; numBytes -= n;}
      else if ((n == 0)||((errno != EAGAIN)&&(errno != EWOULDBLOCK)&&(errno != EINTR))) return false;
   }
   return true;
}

static bool ReceiveAll(int fd, uint8 * data, size_t numBytes, bigtime_t deadline)
{
   while(numBytes > 0)
   {
      if (WaitForSocket(fd, POLLIN, deadline) == false) return false;
      const ssize_t n = recv(fd, data, numBytes, 0);
      if (n > 0) {data += n; numBytes -= n;}
      else if ((n == 0)||((errno != EAGAIN)&&(errno != EWOULDBLOCK)&&(errno != EINTR))) return false;
   }
   return true;
}

static uint32 ReadLittleEndian(const uint8 * b)
{
   return ((uint32)b[0])|(((uint32)b[1])<<8)|(((uint32)b[2])<<16)|(((uint32)b[3])<<24);
}

static void WriteLittleEndian(uint8 * b, uint32 v)
{
   for (int i=0; i<4; i++) b[i] = (uint8)(v>>(8*i));
}

static int32 CheckServer(const String & name)
{
   String host;
   uint16 port;
   if ((IsServerNameValid(name) == false)||(SplitServerName(name, host, port) == false)) return SERVER_CHECK_NOT_PUBLIC;

   const bigtime_t deadline = system_time()+SERVER_TIMEOUT;
   int32 result;
   const int fd = ConnectToServer(host, port, true, deadline, result);
   if (fd < 0) return result;

   // Something listens there.  A MUSCLE server sends a ping back.
   Message ping(PR_COMMAND_PING);
   const uint32 size = ping.FlattenedSize();
   ByteBufferRef buf = GetByteBufferFromPool(8+size);
   if (buf())
   {
      uint8 * b = buf()->GetBuffer();
      WriteLittleEndian(b,   size);
      WriteLittleEndian(b+4, MUSCLE_MESSAGE_ENCODING_DEFAULT);
      ping.Flatten(b+8);

      uint8 header[8];
      if ((SendAll(fd, b, 8+size, deadline))&&(ReceiveAll(fd, header, sizeof(header), deadline)))
      {
         const uint32 encoding = ReadLittleEndian(header+4);
         if ((encoding >= MUSCLE_MESSAGE_ENCODING_DEFAULT)&&(encoding < MUSCLE_MESSAGE_ENCODING_END_MARKER)) result = SERVER_CHECK_OK;
      }
   }
   close(fd);
   return result;
}

#ifdef MUSCLE_ENABLE_SSL

// Waits until (ssl) can continue after it returned (ret).  Returns false if it can't.
static bool WaitForSSL(SSL * ssl, int ret, int fd, bigtime_t deadline)
{
   switch(SSL_get_error(ssl, ret))
   {
      case SSL_ERROR_WANT_READ:  return WaitForSocket(fd, POLLIN,  deadline);
      case SSL_ERROR_WANT_WRITE: return WaitForSocket(fd, POLLOUT, deadline);
      default:                   return false;
   }
}

// Downloads (path) into (retContents), if the server can prove that it is (host)
static bool DownloadFile(const String & host, uint16 port, const String & path, const String & certificates, String & retContents)
{
   const bigtime_t deadline = system_time()+SERVER_TIMEOUT;
   bool ok = false;

   SSL_CTX * ctx = SSL_CTX_new(TLS_client_method());
   if (ctx == NULL) return false;
   SSL_CTX_set_verify(ctx, SSL_VERIFY_PEER, NULL);
   (void) SSL_CTX_set_min_proto_version(ctx, TLS1_2_VERSION);

   int32 result;
   const int fd = (SSL_CTX_load_verify_locations(ctx, certificates(), NULL) == 1) ? ConnectToServer(host, port, false, deadline, result) : -1;
   SSL * ssl = (fd >= 0) ? SSL_new(ctx) : NULL;
   if ((ssl)&&(SSL_set1_host(ssl, host()) == 1)&&(SSL_set_tlsext_host_name(ssl, host()) == 1)&&(SSL_set_fd(ssl, fd) == 1))
   {
      int r;
      while(((r = SSL_connect(ssl)) != 1)&&(WaitForSSL(ssl, r, fd, deadline))) {/* empty */}
      if (r == 1)
      {
         // HTTP 1.0, so that we get the file in one piece
         const String request = String("GET ") + path + " HTTP/1.0\r\nHost: " + host + "\r\nUser-Agent: HiShare/" VERSION_STRING "\r\nConnection: close\r\n\r\n";
         while(((r = SSL_write(ssl, request(), request.Length())) <= 0)&&(WaitForSSL(ssl, r, fd, deadline))) {/* empty */}

         String all;
         char buf[4096];
         while((r > 0)&&(all.Length() < MAX_SERVER_LIST_SIZE))
         {
            while(((r = SSL_read(ssl, buf, sizeof(buf)-1)) <= 0)&&(WaitForSSL(ssl, r, fd, deadline))) {/* empty */}
            if (r > 0) {buf[r] = '\0'; all += buf;}
         }

         // Not a redirection, an error page, or only the start of the file
         const int32 body = all.IndexOf("\r\n\r\n");
         if ((SSL_get_error(ssl, r) == SSL_ERROR_ZERO_RETURN)&&(body > 0)&&(all.StartsWith("HTTP/1."))&&(all.Substring(8, 13).Trim() == "200"))
         {
            retContents = all.Substring(body+4);
            ok = true;
         }
      }
   }
   if (ssl) SSL_free(ssl);
   if (fd >= 0) close(fd);
   SSL_CTX_free(ctx);
   return ok;
}

// Reads the "beshare_addserver = name  # comment" lines, the format that BeShare's list has too
static void ParseServerList(const String & contents, BMessage & msg)
{
   int32 count = 0;
   StringTokenizer lines(contents(), "\r\n");
   const char * line;
   while(((line = lines()) != NULL)&&(count < MAX_LISTED_SERVERS))
   {
      String s(line);
      const int32 hash = s.IndexOf('#');
      if (hash >= 0) s = s.Substring(0, hash);
      const int32 equals = s.IndexOf('=');
      if (equals < 0) continue;

      const String key   = s.Substring(0, equals).Trim();
      const String value = s.Substring(equals+1).Trim();
      if (IsServerNameValid(value) == false) continue;
           if (key == "beshare_addserver")    {msg.AddString("add",    value()); count++;}
      else if (key == "beshare_removeserver") {msg.AddString("remove", value()); count++;}
   }
}

static void GetServerList(BMessage & msg)
{
   BPath path;
   if ((find_directory(B_SYSTEM_DATA_DIRECTORY, &path) != B_OK)||(path.Append("ssl/CARootCertificates.pem") != B_OK)) return;

   String host(SERVER_LIST_HOST), certificates(path.Path());
   uint16 port = 443;

   // For the tests:  another server and the certificate that it uses
   if (getenv("HISHARE_TEST_HOOKS"))
   {
      const char * h = getenv("HISHARE_SERVER_LIST_HOST");
      const char * c = getenv("HISHARE_SERVER_LIST_CERT");
      if (h) (void) SplitServerName(h, host, port);
      if (c) certificates = c;
   }

   String contents;
   if (DownloadFile(host, port, SERVER_LIST_PATH, certificates, contents)) ParseServerList(contents, msg);
}

#else

static void GetServerList(BMessage &) {/* We can't use HTTPS without OpenSSL */}

#endif

struct ServerJob
{
   String name;   // empty if this is about the list
   BMessenger target;
   BMessage reply;
};

static int32 ServerThread(void * arg)
{
   ServerJob * job = static_cast<ServerJob *>(arg);
   if (job->name.Length() > 0) job->reply.AddInt32("result", CheckServer(job->name));
                          else GetServerList(job->reply);
   if (atomic_get(&_stopThreads) == 0) (void) job->target.SendMessage(&job->reply);
   delete job;
   atomic_add(&_threadCount, -1);
   return 0;
}

static status_t StartServerThread(const String & name, const BMessenger & target, const BMessage & reply)
{
   ServerJob * job = new ServerJob;
   job->name   = name;
   job->target = target;
   job->reply  = reply;

   atomic_add(&_threadCount, 1);
   const thread_id t = spawn_thread(ServerThread, "server directory", B_LOW_PRIORITY, job);
   const status_t ret = (t >= 0) ? resume_thread(t) : t;
   if (ret != B_OK)
   {
      if (t >= 0) kill_thread(t);
      atomic_add(&_threadCount, -1);
      delete job;
   }
   return ret;
}

status_t StartServerCheck(const String & name, const BMessenger & target, const BMessage & reply)
{
   return StartServerThread(name, target, reply);
}

status_t StartServerListDownload(const BMessenger & target, uint32 what)
{
   return StartServerThread("", target, BMessage(what));
}

void StopServerThreads()
{
   atomic_set(&_stopThreads, 1);
   for (int i=0; (i<20)&&(atomic_get(&_threadCount) > 0); i++) snooze(100000);
}

};  // end namespace beshare
