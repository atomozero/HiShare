#ifndef SHARE_FILE_TRANSFER_H
#define SHARE_FILE_TRANSFER_H

#include <app/Handler.h>
#include <storage/Entry.h>
#include <storage/File.h>
#include <storage/Directory.h>
#include <interface/Bitmap.h>
#include <interface/Font.h>
#include <interface/ListItem.h>

#include "TransferSecurity.h"
#include "util/Hashtable.h"
#include "util/String.h"
#include "besupport/BThread.h"

#include "BeShareNameSpace.h"

namespace beshare {

// Different ways to disguise our data packets
// to avoid being filtered by evil men in the middle
enum {
   MUNGE_MODE_NONE = 0,   // data is placed in messages as is
   MUNGE_MODE_XOR,        // data is XOR'd first
   NUM_MUNGE_MODES
};

class MD5Looper;
class TransferDiskLooper;
class ShareNetClient;
class ServerConnection;

/* a simple storage class, holds a file offset and a file path */
class OffsetAndPath
{ 
public:
   OffsetAndPath() : _offset(0), _maxBytes(-1), _unchecked(false), _wantMD5(false) {/* empty */}
   OffsetAndPath(off_t offset, const String & path, off_t maxBytes = -1) : _offset(offset), _path(path), _maxBytes(maxBytes), _unchecked(false), _wantMD5(false) {/* empty */}

   void SaveToArchive(BMessage & archive) const
   {
      archive.AddString("path", _path());
      archive.AddInt64("offset", _offset);
      archive.AddInt64("maxbytes", _maxBytes);
   }

   void SetFromArchive(const BMessage & archive)
   {
      const char * p;
      _path = (archive.FindString("path", &p) == B_NO_ERROR) ? p : "";
      if (archive.FindInt64("offset", &_offset) != B_NO_ERROR) _offset = 0;
      if (archive.FindInt64("maxbytes", &_maxBytes) != B_NO_ERROR) _maxBytes = -1;
   }

   off_t _offset;
   String _path;
   off_t _maxBytes;   // max bytes to transfer from _offset for this file (-1 = to end-of-file); used for resume/swarming byte-range requests
   bool _unchecked;   // true iff the downloader wants to start at _offset although he doesn't have what comes before it
   bool _wantMD5;     // true iff the downloader wants to know the MD5 of the whole file
};

/*
 * This class handles the sending and receiving of one or more files 
 * to/from another BeShare client.  It also serves as a BListItem 
 * for the BeShare GUI, so that the user can track the download's
 * progress.
 */
class ShareFileTransfer : public BHandler, public BListItem 
{
public:
   /* This opens a Tracker window that the current file exists in. */
   void OpenCurrentFileFolder();

   /* 
    * Creates a new session.  Call AddFile() on it with whatever files you 
    * want it to access for upload/download, then call Init*Session().
    */
   ShareFileTransfer(const BDirectory & fileDir, const char * localSessionID, uint64 remoteInstallID, uint64 partialHashSize, uint32 bandwidthLimit);

   /*
    * Destroys the ShareFileTransfer object, cancelling any transfer currently in progress. 
    */
   ~ShareFileTransfer();

   /** Save relevant info into (archive) for storage */
   void SaveToArchive(BMessage & archive) const;

   /** Retrieve state from (archive) */
   void SetFromArchive(const BMessage & archive);

   /* 
    * Adds the given file to our list of files to request.
    * (startByteOffset) indicates the first byte to transfer (only
    * meaningful when uploading files)
    * (path) is the sub-path to download to
    */
   void AddRequestedFileName(const char * fileName, off_t startByteOffset, const char * path, BPoint *point, off_t maxBytes = -1);

   /*
    * Initiates an outgoing connection to (hostName, port).  Once connected, behaviour is
    * determined by our file set:  If we have no files to request, we will allow the remote
    * user to request and download files from us, otherwise we will request and download files
    * from him.  Call BeginTransfer() to start the actual transfer of data.
    */
   status_t InitConnectSession(const char * hostName, uint16 port, uint32 remoteIP, const char * remoteSessionID);

   /*
    * Begins listening on a chosen port for incoming connections.  When a connection is received,
    * handle it as described above (in InitConnectSession())
    * If (wait) is false, we will send a message to the MUSCLE server
    * asking the peer client to connect back to us; if it's true, we won't.
    * Call BeginTransfer() to start the actual transfer of data. 
    */
   status_t InitAcceptSession(const char * remoteSessionID);

   /*
    * Begins a session that will allow the remote user to request files to be sent to him.
    * If (sendNotifyQueued) is true, we will send the peer a message telling him that he's 
    * on our queue of things to do (i.e. not ready to be processed yet).
    * Call BeginTransfer() to start the actual transfer of data. 
    */
   status_t InitSocketUploadSession(const ConstSocketRef & socket, uint32 remoteIP, bool sendNotifyQueued);

   /* For downloads:  sets the fingerprint of the sender's key (see TransferSecurity.h), or an empty
    * string if he can't encrypt.  Must be called before the Init*Session() method. */
   void SetPeerKeyFingerprint(const String & fingerprint) {_peerKeyFingerprint = fingerprint;}

   /* For uploads:  if set, we don't send anything to a peer who doesn't use encryption.
    * Must be called before the Init*Session() method. */
   void SetRequireEncryption(bool require) {_requireEncryption = require;}

   /* For downloads:  these users seem to have the same file, so they may help with it.
    * They have to be known to the ShareWindow under these keys. */
   void SetHelperCandidates(const char * fileName, const Queue<String> & userKeys);

   /* Makes this a helper of (forWhom):  it only downloads (length) bytes, from (start) on, of a file that
    * (forWhom) is downloading from somebody else.  Must be called before the Init*Session() method. */
   void SetHelperOf(ShareFileTransfer * forWhom, const char * fileName, const char * path, off_t start, off_t length);

   /* Returns true iff this is only a part of another download */
   bool IsHelper() const {return _isHelper;}

   /* Ends all the helpers of this download, and forgets what they have got so far */
   void StopHelpers();

   /* Handles notification BMessages from the BMessageTransceiverThread */
   virtual void MessageReceived(BMessage * msg);

   /* Handles Messages from the BMessageTransceiverThread */
   void MessageReceived(const MessageRef & msgRef);

   /* BListItem interface */
   virtual void Update(BView * owner, const BFont * font);
   virtual void DrawItem(BView * owner, BRect itemRect, bool complete = false);

   /* Called if we want the list item to show a MIME file icon.
    * Note that this object does not assume ownership of (bmap).
    */
   void SetBitmap(const BBitmap * bmap);

   /* Returns our current set of files to be uploaded or downloaded */
   Hashtable<String, OffsetAndPath> & GetFileSet() {return _fileSet;}

   /* Returns the set of files that we started with at connect time */
   Hashtable<String, OffsetAndPath> & GetOriginalFileSet() {return _origFileSet;}

   /** Returns the originally requeusted set of all time, for display purposes. */
   const Hashtable<String, OffsetAndPath> & GetDisplayFileSet() const {return _displayFileSet;}

   /* Accessors for some miscellaneous state variables */
   bool IsUploadSession() const {return _uploadSession;}
   bool IsConnected() const {return _isConnected;}
   bool IsConnecting() const {return _isConnecting;}
   bool WasConnected() const {return _wasConnected;}
   bool IsWaitingOnLocal() const {return _isWaitingOnLocal;}
   bool IsWaitingOnRemote() const {return _isWaitingOnRemote;}
   bool IsFinished() const {return _isFinished;}
   bool IsAcceptSession() const {return _isAcceptSession;}
   bool IsAccepting() const {return _isAccepting;}

   /* Returns true iff this session is considered to be 'doing something' */
   bool IsActive() const {return ((_isWaitingOnLocal == false)&&(_isFinished == false));}

   /* Call this when you're ready to actually begin the transfer.  */
   void BeginTransfer();

   /* This turns an uploading session back into a queued one */
   void RequeueTransfer();

   /* Tries to execute the currently active file */
   status_t LaunchCurrentItem();

   static status_t FindSharedFile(BFile & retFile, const BDirectory & rootDir, const char * fileName, entry_ref * optRetEntryRef, volatile bool * optShutdownFlag);

   /* Returns the system_time() at which the last packet of data was sent or
    * received, or zero if we are still waiting to start transfer. */
   bigtime_t LastTransferTime() const {return _lastTransferTime;}

   /* Cause this session to abort, with or without an error condition */
   void AbortSession(bool errorOccurred, bool forceNoRestart = false, bool notifyWindow = true);

   /* Try to restart the session (reconnect, etc) */
   void RestartSession();

   /* Return the remote session ID, if known. */
   const char * GetRemoteSessionID() const {return _remoteSessionID();}

   /* The server connection this transfer's remote peer belongs to (may be NULL). */
   void SetConn(ServerConnection * conn) {_conn = conn;}
   ServerConnection * GetConn() const {return _conn;}

   /* Re-binds _conn to the connection that has our remote session ID, if any.
    * Called when an inbound peer identifies itself (PEER_ID / FILE_LIST). */
   void BindConnToRemoteSession();

   /* Connect-back fallback bookkeeping: when our direct TCP connection to a
    * supposedly non-firewalled peer never establishes (wrong/stale advertised
    * address, CGNAT, broken port forwarding), ShareWindow may retry the download
    * once in accept/connect-back mode.  One-shot, to prevent retry cycles. */
   bool TriedConnectBackFallback() const {return _triedConnectBackFallback;}

   /* Forgets the remote host's direct address, so that a subsequent
    * RestartSession() re-initializes us in accept (connect-back) mode
    * instead of connecting out to the same unreachable address again. */
   void ForgetRemoteAddress() {_remoteHostName = ""; _remotePort = 0;}

   /* Returns true if something went wrong in the download */
   bool ErrorOccurred() const {return _errorOccurred;}

   /* Set this false so that this upload never begins!  (Makes BeginTransfer() a no-op) */
   void SetBeginTransferEnabled(bool e) {_beginTransferEnabled = e;}

   /* Return the state of the transfer-enabled flag */
   bool GetBeginTransferEnabled() const {return _beginTransferEnabled;}

   /* Returns an estimate of the number of bytes this session still has left to upload. */
   uint64 GetNumBytesLeftToUpload(const ShareNetClient * snc) const;

   /* Returns the IP address of the remote user for an upload.
    * Returns zero if IP address isn't known. 
    */
   uint32 GetRemoteIP() const {return _remoteIP;}

   /** Returns the install ID of the computer we are connected to (or zero if unknown).  */
   uint64 GetRemoteInstallID() const {return _remoteInstallID;}

   /** Updates our displayed username from the name database.  Doesn't refresh the display tho */
   void UpdateRemoteUserName();

   /** Changes our local-session-ID.  Useful when the local session ID wasn't known at construct time. */
   status_t SetLocalSessionID(const String & id) {_localSessionID = id; return B_NO_ERROR;}

   /** Sets a bandwidth limit for this session in bytes/sec.  Zero means 'no limit'.  May be called at any time. */
   void SetBandwidthLimit(uint32 limit);

   /** Returns the current bandwidth limit for this session in bytes/sec.  Zero means 'no limit'. */
   uint32 GetBandwidthLimit() const {return _bandwidthLimit;}

   /** Called by the ShareWindow whenever an asynchronous-file-scan has completed. */
   void SharesScanComplete();

   /** Called if our request for a callback was rejected */
   void TransferCallbackRejected(uint64 banTimeLeft);

   enum 
   {
      TRANSFER_COMMAND_CONNECTED_TO_PEER='tshr', 
      TRANSFER_COMMAND_DISCONNECTED_FROM_PEER,
      TRANSFER_COMMAND_FILE_LIST,      // a list of files the remote user would like to download
      TRANSFER_COMMAND_FILE_HEADER,    // contains filename, attributes, etc.
      TRANSFER_COMMAND_FILE_DATA,      // a chunk of the file's contents
      TRANSFER_COMMAND_DEPRECATED,     // was the on-empty message
      TRANSFER_COMMAND_NOTIFY_QUEUED,  // tells the receiving session he's being put on a wait list to download
      TRANSFER_COMMAND_MD5_SEND_READ_DONE, // sent to us by our MD5Looper when it's done
      TRANSFER_COMMAND_MD5_RECV_READ_DONE, // sent to us by our MD5Looper when it's done
      TRANSFER_COMMAND_PEER_ID,            // just communicates the requester's name & sessionID
      TRANSFER_COMMAND_REJECTED,           // tell wannabe downloader his requested has been denied
      TRANSFER_COMMAND_FILE_MD5,           // the MD5 of a whole file, for a downloader who asked for it
      // The codes above are part of the protocol:  add new ones only below
      TRANSFER_COMMAND_DISK_ACCESS_DONE,   // sent to us by our TransferDiskLooper when it has results
      TRANSFER_COMMAND_FILE_MD5_DONE,      // sent to us by our MD5Looper when it has hashed a whole file
      TRANSFER_COMMAND_CHECK_HELPERS       // sent to us by our helpers when there is something to do
   };

private:
   // Until it has arrived completely, a file is stored under another name (see PARTIAL_FILE_SUFFIX)
   String GetPartialFileKey(const String & path, const String & partialName) const;
   status_t ClaimPartialFile(const String & fileName, const String & path, const String & partialName);
   void ClaimPartialFiles();
   void ReleasePartialFile(const String & fileName);
   void ReleasePartialFiles();
   bool HasRoomFor(const BDirectory & dir, off_t numBytes) const;
   status_t OpenDownloadFile(const BDirectory & dir, const String & path, off_t startByte);
   void FinishDownloadFile();

   // Downloading a file from several users:  We download it from its beginning on, as usual.  Each helper
   // gets a part of what is left, always up to where the part of the previous helper starts, and stores it
   // in a file of its own.  When we have arrived at such a part, it is appended to our file.
   struct Segment
   {
      Segment() : _start(0), _length(0), _helper(NULL), _hasFile(false) {/* empty */}
      off_t GetSize() const;       // how much of it has arrived

      off_t _start;
      off_t _length;
      ShareFileTransfer * _helper; // NULL if he is done
      String _userKey;
      String _md5;                 // of the whole file that the helper has
      bool _hasFile;
      entry_ref _file;
      String _claim;
   };
   void CheckHelpers();
   void StartHelpers();
   void HelperGone(ShareFileTransfer * helper);
   int32 GetSegmentOf(const ShareFileTransfer * helper) const;
   bool IsUsable(const Segment & segment) const;
   bool IsComplete(const Segment & segment) const;
   void DropSegment(uint32 index);
   void JoinSegments();
   void AppendNextPart();
   void VerifyFile();
   void FileVerified(const String & md5);
   status_t OpenSegmentFile(const BDirectory & dir, const String & path);
   bool HasJoined() const {return ((_joinedFile.HasChars())&&(_joinedFile == _currentRemoteName));}
   off_t GetBytesFromHelpers() const;
   off_t GetBytesPerSecond() const;
   uint32 GetSessionLimit() const {return (_bandwidthLimit > 0) ? muscleMax((uint32)1, _bandwidthLimit/_limitDivisor) : 0;}
   void SetLimitDivisor(uint32 divisor);
   void UpdateLimits();
   void ApplySessionLimit();
   status_t StartFileMD5(const entry_ref & file, const String & fileName);
   void DownloadsFinished();

   void DrawText(BView * lv, const BRect & r, const BBitmap * b, const char * text, float y, float labelBottom);
   ThreadWorkerSessionRef GetTransferSessionRef() const;
   String GetFileSizeDataString(int64 bd, int64 fs) const;

   void DoUpload();
   bool DoUploadAux();  // Should be called by DoUpload() only!
   void SendNotifyQueuedMessage();
   void UpdateTransferTime();
   void ResetTransferTime();

   // The contents of the files are read and written in another thread
   TransferDiskLooper * GetDiskLooper();
   void CancelDiskAccess();
   status_t ReadNextChunk();
   void AdjustChunkSize();
   void HandleDiskResults();
   status_t GetNextTransceiverEvent(uint32 & retCode, MessageRef & retMsg);

   const BDirectory _dir;

   Hashtable<String, BPoint> _pointSet;                    // Location of the file in case drag&dropped
   Hashtable<String, OffsetAndPath> _fileSet;              // set of files to request from remote peer -> starting byte offset
   Hashtable<String, OffsetAndPath> _origFileSet;          // backup of the file set, for restarts
   Hashtable<String, OffsetAndPath> _displayFileSet;       // original set, for display purposes only
   HashtableIterator<String, OffsetAndPath> _fileSetIter;  // keeps track of where we are in our fileset for uploading

   Hashtable<MD5Looper *, bool> _md5Loopers;

   BFile _currentFile;                                     // while the disk looper has something to do, it is the only one to use this
   entry_ref _currentFileEntry;
   String _currentFileName;
   String _currentRemoteName;                              // what the sender calls the current file
   Hashtable<String, String> _partialNames;                // remote file name -> name of the unfinished file
   Hashtable<String, String> _partialFileClaims;           // remote file name -> key in the set of all claimed files

   // Used to calculate a running average of the transfer rate
   class TransferStamp
   {
   public:
      TransferStamp() : _when(0), _numBytes(0) {/* empty */}
      TransferStamp(uint64 when, uint64 numBytes) : _when(when), _numBytes(numBytes) {/* empty */}

      uint64 GetWhen() const {return _when;}
      uint64 GetNumBytes() const {return _numBytes;}
   
   private:
      uint64 _when;
      uint64 _numBytes;
   };
       
   Queue<TransferStamp> _transferStamps;

   off_t _currentFileSize;
   off_t _currentFileBytesDone;
   off_t _currentFileStartOffset;   // byte offset this file's upload started at (for byte-range bounding)
   off_t _currentFileMaxBytes;      // max bytes to send from _currentFileStartOffset (-1 = to EOF)
   TransferDiskLooper * _diskLooper;
   size_t _chunkSize;               // how much we read at once when uploading
   off_t _bytesRead;                // how much of the current file has been read so far
   MessageRef _nextChunk;           // has been read, but not sent yet
   ssize_t _nextChunkSize;
   bool _readPending;               // true iff the next chunk is being read
   bool _readAtEnd;                 // true iff there is nothing left to read
   bool _sendWhenRead;              // true iff the next chunk should be sent as soon as it has been read
   bigtime_t _lastChunkSentAt;
   int32 _pendingWrites;            // how many chunks of our download still have to be written
   bool _hasHeldEvent;              // true iff there is an event that has to wait for them
   uint32 _heldEventCode;
   MessageRef _heldEvent;
   off_t _saveLastFileSize;
   off_t _saveLastFileBytesDone;
   bool _autoRestart;

   BMessageTransceiverThread * _mtt;

   String _peerKeyFingerprint;           // the key that we expect from the sender
   bool _requireEncryption;
   TransferSecurityStateRef _security;   // what the network thread found out about the current connection

   bool _uploadSession;
 
   const BBitmap * _bitmap;
   float _fontHeight;
   float _fontAscent;

   ServerConnection * _conn;
   String _localSessionID;
   String _remoteSessionID;
   String _remoteUserName;
   String _displayRemoteUserName;
   String _remoteHostName;
   int _remotePort;
   uint32 _remoteIP;         // used for bans

   uint16 _acceptingOn;      // port we're accepting on, if we're accepting
   bool _isAccepting;        // true iff we're listening on a local port for incoming connections
   bool _isAcceptSession;    // true iff we were started via InitAcceptSession()
   bool _isConnecting;       // true iff we're in the process of establishing an outgoing connection
   bool _isConnected;        // true iff the connection to the peer is established
   bool _isWaitingOnLocal;   // true iff we've been queued until the local computer has room for us
   bool _isWaitingOnRemote;  // true iff we've been queued until the remote computer has room for us
   bool _wasConnected;       // true iff are connected now, or were connected previously
   bool _errorOccurred;      // true iff something went wrong
   bool _isFinished;         // true iff we have nothing more to do
   bool _triedConnectBackFallback;  // true iff we already retried this download via connect-back

   int _currentFileIndex;
   bool _currentFileIsPartial;   // true iff the current download still has to be given its real name
   int _origFileSetSize;

   float _animShift;
   bigtime_t _lastTransferTime;

   volatile bool _shutdownFlag;

   bool _beginTransferEnabled;
   bool _uploadWaitingForSendToFinish;

   int32 _mungeMode;         // what mode we should use for this session, given a choice
   uint64 _remoteInstallID;
   uint64 _partialHashSize;

   uint32 _bandwidthLimit;

   uint64 _lastRefreshTime;

   Hashtable<String, Queue<String> > _helperCandidates;   // file name -> keys of the users who seem to have it too
   Queue<Segment> _segments;                              // sorted, without gaps, up to the end of the file
   String _currentFileMD5;                                // according to the sender, or empty
   bool _restartingForSegments;                           // true while we restart after appending segments
   bool _joining;                                         // true iff we are appending segments or verifying the result
   String _joinedFile;                                    // what the sender calls the file that we have appended segments to
   String _joinedMD5;                                     // what its MD5 has to be in the end
   off_t _rateOffset;                                     // where the current file was at ...
   bigtime_t _rateSince;                                  // ... this time
   uint32 _limitDivisor;                                  // how many sessions have to share our bandwidth limit

   bool _isHelper;
   ShareFileTransfer * _helperOf;                         // NULL when he doesn't need us anymore
   off_t _segmentStart;
   off_t _segmentLength;

   Hashtable<MD5Looper *, String> _fileMD5Loopers;        // -> name of the file
   bool _closeAfterMD5;                                   // true iff everything but an MD5 has been sent

   MessageRef _saveFileListMessage;
   uint64 _banEndTime;
};

};  // end namespace beshare

#endif
