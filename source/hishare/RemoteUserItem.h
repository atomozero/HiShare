#ifndef REMOTE_USER_H
#define REMOTE_USER_H

#include "message/Message.h"
#include "CLVEasyItem.h"
#include "BeShareNameSpace.h"

class BBitmap;

namespace beshare {

class RemoteFileItem;
class ShareWindow;
class ServerConnection;

// This class represents a single remote user and his current matching file set
class RemoteUserItem : public CLVEasyItem
{
public:
   RemoteUserItem(ShareWindow * owner, const char * sessionID);

   ~RemoteUserItem();

   void SetHandle(const char * handle, const char * displayHandle);
   void SetStatus(const char * status, const char * displayStatus);
   void SetHostName(const char * hostName) {_hostName = hostName;}
   void SetPort(int port) {_port = port;}
   void SetInstallID(uint64 id) {_installID = id;}
   void SetClient(const char * client, const char * displayClient);
   void SetSupportsPartialHash(bool sph) {_supportsPartialHash = sph;}
   void SetKeyFingerprint(const String & f) {_keyFingerprint = f;}
   void SetSupportsRanges(bool s) {_supportsRanges = s;}
   void SetSupportsFileMD5(bool s) {_supportsFileMD5 = s;}

   virtual void DrawItemColumn(BView* owner, BRect item_column_rect, int32 column_index, bool complete);

   void PutFile(const char * fileName, const MessageRef & fileAttrs);
   void RemoveFile(const char * fileName);
   void ClearFiles();

   const RemoteFileItem * GetFile(const char * fileName) const {return _files.GetWithDefault(fileName, NULL);}
   int GetNumFiles() const {return _files.GetNumItems();}

   const char * GetSessionID() const {return _sessionID();}
   const char * GetVerbatimHandle() const {return _handle();}
   const char * GetDisplayHandle() const {return _displayHandle();}
   const char * GetVerbatimStatus() const {return _status();}
   const char * GetDisplayStatus() const {return _displayStatus();}
   const char * GetHostName() const {return _hostName();}
   const char * GetBandwidthLabel() const {return _bandwidthLabel();}
   int GetPort() const {return _port;}
   uint64 GetInstallID() const {return _installID;}
   const char * GetVerbatimClient() const {return _client();}
   const char * GetDisplayClient() const {return _displayClient();}
   bool GetSupportsPartialHash() const {return _supportsPartialHash;}
   const String & GetKeyFingerprint() const {return _keyFingerprint;}   // empty if he can't encrypt what he sends
   bool GetSupportsRanges() const {return _supportsRanges;}
   bool GetSupportsFileMD5() const {return _supportsFileMD5;}   // and to start anywhere in a file

   int Compare(const RemoteUserItem * i2, int32 sortKey) const;

   ShareWindow * GetOwner() const {return _owner;}

   /* The server connection this user was seen on. */
   void SetConn(ServerConnection * conn);
   ServerConnection * GetConn() const {return _conn;}

   /* The key under which this user is stored in ShareWindow's user table:
    * "<connID>:<sessionID>", so that identical session IDs on different
    * servers don't collide.  Valid once SetConn() has been called. */
   const char * GetUserKey() const {return _userKey();}

   String GetUserString() const;

   bool GetFirewalled() const {return _firewalled;}
   void SetFirewalled(bool f);

   void SetIsBot(bool isBot) {_isBot = isBot;}
   bool IsBot() const {return _isBot;}

   void SetBandwidth(const char * label, uint32 bps);
   uint32 GetBandwidth() const {return _bandwidth;}

   void SetNumSharedFiles(int32 nsf);
   int32 GetNumSharedFiles() const {return _numSharedFiles;}

   void SetUploadStats(uint32 curUploads, uint32 maxUploads);

private:
   float GetLoadFactor() const;

   ShareWindow * _owner;
   ServerConnection * _conn;
   String _sessionID;
   String _userKey;
   String _handle;
   String _displayHandle;
   String _status;
   String _displayStatus;
   String _hostName;
   String _client;
   String _displayClient;
   int _port;
   bool _firewalled;
   bool _isBot;
   uint32 _curUploads;
   uint32 _maxUploads;
   bool _supportsPartialHash;
   String _keyFingerprint;
   bool _supportsRanges;
   bool _supportsFileMD5;

   Hashtable<const char *, RemoteFileItem *> _files;

   String _bandwidthLabel;
   uint32 _bandwidth;

   int32 _numSharedFiles;

   uint64 _installID;
};

};  // end namespace beshare


#endif
