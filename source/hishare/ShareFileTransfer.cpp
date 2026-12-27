#include "ShareFileTransfer.h"
#include "ShareNetClient.h"
#include "ShareStrings.h"
#include "ShareWindow.h"
#include <app/Roster.h>
#include <support/Autolock.h>
#include <kernel/OS.h>
#include <kernel/fs_attr.h>
#include <interface/ListView.h>
#include <interface/Region.h>
#include <storage/Mime.h>
#include <storage/NodeInfo.h>
#include <storage/Path.h>
#include <storage/Volume.h>

#include "dataio/TCPSocketDataIO.h"
#include "util/StringTokenizer.h"
#include "iogateway/MessageIOGateway.h"
#include "reflector/RateLimitSessionIOPolicy.h"
#include "besupport/ConvertMessages.h"

#include "Colors.h"
#include "ChatWindow.h"

#include "ShareUtils.h"
#include "md5.h"

namespace beshare {

#define MD5_DIGEST_SIZE 16
#define ANIM_RECT_SPACING 16
#define ANIM_RECT_WIDTH   16

#define MAX_TRANSFER_STAMP_QUEUE_SIZE 30
#define MIN_CHUNK_SIZE     ((size_t)(8*1024))    // how much of a file we send at once
#define MAX_CHUNK_SIZE     ((size_t)(128*1024))
#define MAX_PENDING_WRITES 16                   // don't take more data until the disk has kept up

#define MAX_HELPERS        3                    // per file
#define MIN_SEGMENT_SIZE   ((off_t)(1024*1024))
#define MIN_HELP_SECONDS   10                   // don't bother others if we are done in less
#define APPEND_SIZE        (1024*1024)
#define SEGMENT_ATTRIBUTE  "hishare:segment"    // marks the file of a helper, that nobody needs after a crash

#define OPTIONAL_REFRESH_INTERVAL 100000  // 100ms max update rate

static rgb_color ModifyColor(rgb_color col, int delta)
{
   int vars[3] = {col.red, col.green, col.blue};
   int max = muscleMax(vars[0], muscleMax(vars[1], vars[2])); 
   bool allSame = ((vars[0] == vars[1])&&(vars[1] == vars[2]));
   for (int i=0; i<3; i++) if ((allSame)||(vars[i] != max)) vars[i] += delta;

   col.red   = (uint8) muscleClamp(vars[0], 0, 255);
   col.green = (uint8) muscleClamp(vars[1], 0, 255);
   col.blue  = (uint8) muscleClamp(vars[2], 0, 255);
   return col;
}

// Make sure (path) doesn't try to go up any levels.  If it does, make it blank
static void CheckPath(String & path);
static void CheckPath(String & path)
{
  if ((path()[0] == '/')||(path.StartsWith("../"))||(path.EndsWith("/.."))||(path.IndexOf("/../") >= 0)||(path.Equals(".."))) path = "";
}



// The next name to try when (name) is taken:  "foo" -> "foo 2" -> "foo 3"
static String NextFileName(const String & name)
{
   const int32 lastSpace = name.LastIndexOf(' ');
   if (lastSpace >= 0)
   {
      const String lastWord = name.Substring(lastSpace+1);
      bool isNumber = ((lastWord.Length() > 0)&&(lastWord.Length() < 9));
      for (uint32 i=0; i<lastWord.Length(); i++) if ((lastWord[i] < '0')||(lastWord[i] > '9')) isNumber = false;
      if (isNumber)
      {
         char buf[16];
         sprintf(buf, "%i", atoi(lastWord())+1);
         return name.Substring(0, lastSpace+1)+buf;
      }
   }
   return name+" 2";
}

// The name under which (name) is stored until it has arrived completely
static String PartialFileName(const String & name)
{
   const uint32 maxLength = B_FILE_NAME_LENGTH-1-strlen(PARTIAL_FILE_SUFFIX);
   String ret(name);
   if (ret.Length() > maxLength)
   {
      uint32 len = maxLength;
      while((len > 0)&&((ret[len] & 0xC0) == 0x80)) len--;  // don't cut a UTF-8 character in two
      ret = ret.Substring(0, len);
   }
   return ret+PARTIAL_FILE_SUFFIX;
}

// The unfinished files that the running downloads write to, by path, so that two downloads
// of the same file never share one.  Used by the window's thread only.
static Hashtable<String, bool> _claimedPartialFiles;

/* Abstract base class */
class MD5Looper : public BLooper 
{
public:
   MD5Looper() : BLooper(NULL, B_LOW_PRIORITY)
   {
      // empty
   }

   status_t StartProcessing(int32 replyCode, const MessageRef & msgRef, const BMessenger & replyTo, volatile bool * shutdownFlag)
   {
      _replyCode = replyCode;
      _msgRef    = msgRef;
      _replyTo   = replyTo; 
      _shutdownFlag = shutdownFlag;

      if (Run() >= 0)
      {
         BMessage whatever;
         PostMessage(&whatever);  // just to get us going
         return B_NO_ERROR;
      }
      else return B_ERROR;
   }

   virtual void MessageReceived(BMessage *) = 0;

   void AddEntryRef(const entry_ref & ref, const char * path, off_t maxBytes = -1) {_entryRefs.AddTail(ref); _entryPaths.AddTail(path); _entryMaxBytes.AddTail(maxBytes);}
   MessageRef GetMessageRef() {return _msgRef;}

protected:
   void Reply()
   {
      BMessage reportDone(_replyCode);
      reportDone.AddPointer("from", this);
      (void) _replyTo.SendMessage(&reportDone);
   }

   int32 _replyCode;
   Queue<entry_ref> _entryRefs;
   Queue<String> _entryPaths;
   Queue<off_t> _entryMaxBytes;   // per-file byte-range length for the request (-1 = whole file)
   MessageRef _msgRef;
   BMessenger _replyTo;
   volatile bool * _shutdownFlag;
};


/* Background thread used for reading MD5 hashcodes into our TRANSFER_COMMAND_FILE_LIST method, for sending */
class MD5SendLooper : public MD5Looper
{
public:
   MD5SendLooper(const Hashtable<String, OffsetAndPath> & fileSet, const Hashtable<String, String> & partialNames, const BDirectory & dir, off_t bytesFromBack) : _fileSet(fileSet), _partialNames(partialNames), _dir(dir), _bytesFromBack(bytesFromBack) {/* empty */}

   virtual void MessageReceived(BMessage *)
   {
      Message & msg = *_msgRef();

      HashtableIterator<String, OffsetAndPath> iter = _fileSet.GetIterator();
      const String * next;
      while(((_shutdownFlag == NULL)||((*_shutdownFlag) == false))&&((next = iter.GetNextKey()) != NULL))
      {
         const OffsetAndPath * nextValue = iter.GetNextValue();

         msg.AddString("files", next->Cstr());
         _unchecked.AddTail(nextValue->_unchecked ? nextValue->_offset : (off_t)-1);
         _wantMD5.AddTail(nextValue->_wantMD5);

         BDirectory dir(_dir);
         String path(nextValue->_path);
         CheckPath(path);
         StringTokenizer tok(path(), "/");
         const char * nextDir;
         while((nextDir = tok.GetNextToken()) != NULL)
         {
            BDirectory subDir(&dir, nextDir);
            if (subDir.InitCheck() == B_NO_ERROR) dir = subDir;
            else
            {
               dir.Unset();  // oops, nevermind;  file doesn't exist
               break;
            }
         }

         // Resume the unfinished file if there is one.  Otherwise look at the file with the real name:
         // it may be complete, or left unfinished by a version that didn't mark such files.
         BEntry ent;
         const String * partialName = _partialNames.Get(*next);
         if ((partialName == NULL)||(ent.SetTo(&dir, partialName->Cstr()) != B_NO_ERROR)||(ent.Exists() == false)) ent.SetTo(&dir, next->Cstr(), true);
         entry_ref er;
         (void) ent.GetRef(&er);
         AddEntryRef(er, nextValue->_path(), nextValue->_maxBytes);
      }

      int numRefs = _entryRefs.GetNumItems();
      // Only emit the "maxbytes" byte-range fields when at least one file is bounded, so ordinary
      // whole-file requests stay byte-identical to stock BeShare.  When emitted, one is added per
      // file (aligned with "files"/"offsets") so the uploader can read them by index.
      bool anyBound = false;
      for (int i=0; i<numRefs; i++) if ((i < (int)_entryMaxBytes.GetNumItems())&&(_entryMaxBytes[i] >= 0)) { anyBound = true; break; }
      bool anyUnchecked = false, anyMD5 = false;
      for (int i=0; i<numRefs; i++)
      {
         if (_unchecked[i] >= 0) anyUnchecked = true;
         if (_wantMD5[i]) anyMD5 = true;
      }
      for (int i=0; i<numRefs; i++)
      {
         if (anyUnchecked) msg.AddBool("unchecked", (_unchecked[i] >= 0));
         if (anyMD5) msg.AddBool("wantmd5", _wantMD5[i]);

         // Add current file length and md5, if any
         off_t fileOffset = 0;  // i.e. autodetect file size for offset
         uint8 digest[MD5_DIGEST_SIZE];
         off_t retBytesHashed = 0;
         if (_unchecked[i] >= 0) fileOffset = _unchecked[i];
                            else (void) HashFileMD5(BEntry(&_entryRefs[i], true), fileOffset, _bytesFromBack, retBytesHashed, digest, _shutdownFlag);
         msg.AddInt64("offsets", fileOffset);
         msg.AddString("beshare:Path", _entryPaths[i]);
         if (_bytesFromBack > 0) msg.AddInt64("numbytes", retBytesHashed);
         if (anyBound) msg.AddInt64("maxbytes", (i < (int)_entryMaxBytes.GetNumItems()) ? _entryMaxBytes[i] : (off_t)-1);
         msg.AddData("md5", B_RAW_TYPE, digest, ((fileOffset > 0)&&(_unchecked[i] < 0)) ? sizeof(digest) : 1);
      }
      Reply();
   }

private:
   Hashtable<String, OffsetAndPath> _fileSet;
   Hashtable<String, String> _partialNames;
   BDirectory _dir;
   off_t _bytesFromBack;
   Queue<off_t> _unchecked;   // where to start, or -1 if we continue what we have
   Queue<bool> _wantMD5;
};


/* Background thread used for reading MD5 hashcodes from files to verify them against the codes sent by the remote client */
class MD5ReceiveLooper : public MD5Looper
{
public:
   virtual void MessageReceived(BMessage *)
   {
      Message * msg = _msgRef.GetItemPointer();
      int numRefs = _entryRefs.GetNumItems();
      for (int i=0; i<numRefs; i++) 
      {
         // Check to see if the requestor already has the beginning of this file
         // If he does, we can do the old auto-resume-download trick!
         off_t offset = 0LL;
         bool unchecked;
         if ((msg->FindBool("unchecked", i, &unchecked) == B_NO_ERROR)&&(unchecked)) continue;  // he only wants this part
         if ((msg->FindInt64("offsets", i, &offset) == B_NO_ERROR)&&(offset > 0))
         {
            off_t uploadOffset = 0LL;  // default to starting the upload at the beginning of the file
            const uint8 * hisDigest;
            uint32 numBytes;
            if ((msg->FindData("md5", B_RAW_TYPE, i, (const void **) &hisDigest, &numBytes) == B_NO_ERROR)&&(numBytes == MD5_DIGEST_SIZE))
            {
               // Okay, the requestor has told us enough so that we can check our local file...
               uint8 myDigest[MD5_DIGEST_SIZE];
               for (size_t h=0; h<ARRAYITEMS(myDigest); h++) myDigest[h] = 'x';  // so I know when it hasn't been overwritten

               off_t onSuccessOffset = offset;  // save this now, as we might change it below, but need it later

               off_t readLength = 0;
               if ((msg->FindInt64("numbytes", i, (int64*)&readLength) == B_NO_ERROR)&&(readLength <= offset))
               {
                  // He's requesting that we only verify the bytes from (offset-readLength) to (offset).
                  // This "partial verify" mode is new for BeShare 2.07, but speeds up verification of
                  // large files a lot.
                  // This is weird looking, but it works... essentially
                  // readLength now gets the value to seek too,
                  // and offset is now the number of bytes to hash.
                  // Just the opposite of the var names, but, oh well
                  off_t temp = readLength;     
                  readLength = offset - readLength;  // readLength is now the seekTo value
                  offset = temp;                     // and offset is now the numBytes value
               }

               off_t retBytesHashed = 0;
               BFile tempFile;
               if ((HashFileMD5(BEntry(&_entryRefs[i], true), offset, readLength, retBytesHashed, myDigest, _shutdownFlag) == B_NO_ERROR)&&
                   (memcmp(hisDigest, myDigest, sizeof(myDigest)) == 0)) uploadOffset = onSuccessOffset;
            }
            msg->ReplaceInt64(false, "offsets", i, uploadOffset);
         }
      }
      Reply();
   }
};

/* Background thread that calculates the MD5 of one whole file */
class FileMD5Looper : public MD5Looper
{
public:
   FileMD5Looper(const entry_ref & file) : _file(file) {/* empty */}

   virtual void MessageReceived(BMessage *)
   {
      off_t len = 0, numHashed;
      uint8 digest[MD5_DIGEST_SIZE];
      if (HashFileMD5(BEntry(&_file, true), len, 0, numHashed, digest, _shutdownFlag) == B_NO_ERROR)
      {
         char buf[3];
         for (size_t i=0; i<sizeof(digest); i++)
         {
            sprintf(buf, "%02x", digest[i]);
            _md5 += buf;
         }
      }
      Reply();
   }

   // Only to be called after we have replied.  Returns an empty string if it didn't work.
   const String & GetMD5() const {return _md5;}

private:
   const entry_ref _file;
   String _md5;
};

// A little paranoia, because of downloads that couldn't be resumed (TCP should handle this BUT...)
static uint32 CalculateChecksum(const uint8 * data, size_t bufSize)
{
   uint32 sum = 0L;
   for (size_t i=0; i<bufSize; i++) sum += (*(data++)<<(i%24));
   return sum;
}


/* Background thread that reads and writes the contents of a transfer's files, so that the
 * window never has to wait for the disk.  The transfer must not touch a file that it has
 * passed to us until it got all the results, or has called Cancel().
 */
class TransferDiskLooper : public BLooper
{
public:
   TransferDiskLooper(const BMessenger & replyTo) : BLooper("transfer disk access"), _replyTo(replyTo), _generation(0), _failed(false) {/* empty */}

   struct Result
   {
      enum {OKAY, FILE_ERROR, BAD_CHECKSUM, UNKNOWN_FORMAT};

      Result() : _isRead(false), _isAppend(false), _status(OKAY), _numBytes(0), _myChecksum(0), _hisChecksum(0) {/* empty */}

      bool _isRead;
      bool _isAppend;
      int _status;
      ssize_t _numBytes;     // after reading, 0 means the end of the file
      MessageRef _msg;       // the message to send, after reading
      uint32 _myChecksum;
      uint32 _hisChecksum;
   };

   // Reads up to (maxBytes) from (file) and makes a TRANSFER_COMMAND_FILE_DATA Message of them
   status_t Read(BFile * file, size_t maxBytes, int32 mungeMode) {return AddJob(Job(file, MessageRef(), maxBytes, mungeMode));}

   // Writes the contents of (msg), a TRANSFER_COMMAND_FILE_DATA Message, to (file)
   status_t Write(BFile * file, const MessageRef & msg) {return AddJob(Job(file, msg, 0, 0));}

   // Appends (numBytes) bytes of (from), from (offset) on, to (file)
   status_t Append(BFile * file, const entry_ref & from, off_t offset, size_t numBytes)
   {
      Job job(file, MessageRef(), numBytes, 0);
      job._isAppend = true;
      job._from     = from;
      job._offset   = offset;
      return AddJob(job);
   }

   status_t GetNextResult(Result & retResult)
   {
      BAutolock a(_queueLock);
      return _results.RemoveHead(retResult);
   }

   // Forgets everything there is still to do, and all results.  Waits for the access that is going on.
   void Cancel()
   {
      BAutolock w(_workLock);
      BAutolock a(_queueLock);
      _generation++;
      _jobs.Clear();
      _results.Clear();
      _failed = false;
   }

   virtual void MessageReceived(BMessage * msg)
   {
      if (msg->what != 'work') {BLooper::MessageReceived(msg); return;}

      if (DoNextJob()) _replyTo.SendMessage(ShareFileTransfer::TRANSFER_COMMAND_DISK_ACCESS_DONE);
   }

private:
   // Returns true iff the transfer has to be told that there are results
   bool DoNextJob()
   {
      BAutolock w(_workLock);
      Job job;
      uint32 generation;
      {
         BAutolock a(_queueLock);
         if (_jobs.RemoveHead(job) != B_NO_ERROR) return false;   // it was cancelled
         if (_failed) return false;   // or there would be a hole in the file
         generation = _generation;
      }

      Result result;
           if (job._isAppend) DoAppend(job, result);
      else if (job._msg())    DoWrite(job, result);
      else                    DoRead(job, result);

      BAutolock a(_queueLock);
      if (generation != _generation) return false;

      const bool wasEmpty = _results.IsEmpty();
      _results.AddTail(result);
      if (result._status != Result::OKAY) _failed = true;
      return wasEmpty;   // otherwise he knows already
   }

   struct Job
   {
      Job() : _file(NULL), _maxBytes(0), _mungeMode(0), _isAppend(false), _offset(0) {/* empty */}
      Job(BFile * file, const MessageRef & msg, size_t maxBytes, int32 mungeMode) : _file(file), _msg(msg), _maxBytes(maxBytes), _mungeMode(mungeMode), _isAppend(false), _offset(0) {/* empty */}

      BFile * _file;
      MessageRef _msg;
      size_t _maxBytes;
      int32 _mungeMode;
      bool _isAppend;
      entry_ref _from;
      off_t _offset;
   };

   status_t AddJob(const Job & job)
   {
      BAutolock a(_queueLock);
      if (_jobs.AddTail(job) != B_NO_ERROR) return B_NO_MEMORY;
      return PostMessage('work');
   }

   void DoAppend(const Job & job, Result & result)
   {
      result._isAppend = true;
      result._status = Result::FILE_ERROR;

      BFile from(&job._from, B_READ_ONLY);
      uint8 * buf = new uint8[job._maxBytes];
      if ((from.InitCheck() == B_NO_ERROR)&&
          (from.ReadAt(job._offset, buf, job._maxBytes) == (ssize_t) job._maxBytes)&&
          (job._file->Write(buf, job._maxBytes) == (ssize_t) job._maxBytes))
      {
         result._status   = Result::OKAY;
         result._numBytes = job._maxBytes;
      }
      delete [] buf;
   }

   void DoRead(const Job & job, Result & result)
   {
      result._isRead = true;
      result._status = Result::FILE_ERROR;

      MessageRef msg = GetMessageFromPool(ShareFileTransfer::TRANSFER_COMMAND_FILE_DATA);
      uint8 * data;
      if ((msg() == NULL)||(msg()->AddData("data", B_RAW_TYPE, NULL, job._maxBytes) != B_NO_ERROR)||
          (msg()->FindDataPointer("data", B_RAW_TYPE, (void **) &data, NULL) != B_NO_ERROR))
      {
         WARN_OUT_OF_MEMORY;
         return;
      }

      result._numBytes = job._file->Read(data, job._maxBytes);
      if (result._numBytes < 0) return;
      result._status = Result::OKAY;
      if (result._numBytes == 0) return;

      // Optional data-munging to fool censorious routers and such.
      // If it's a munge we don't know, we leave the data as-is.
      if (job._mungeMode == MUNGE_MODE_XOR)
      {
         for (ssize_t x=0; x<result._numBytes; x++) data[x] ^= 0xFF;
         msg()->AddInt32("mm", job._mungeMode);  // so remote peer will know how we're encoding the data
      }
      msg()->AddInt32("chk", CalculateChecksum(data, result._numBytes));

      if ((size_t)result._numBytes < job._maxBytes)
      {
         // oops!  Better chop the extra bytes out of the field!
         msg()->AddData("temp", B_RAW_TYPE, data, result._numBytes);  // copy just the valid bytes
         msg()->Rename("temp", "data");                               // and replace the old buffer
      }
      result._msg = msg;
   }

   void DoWrite(const Job & job, Result & result)
   {
      Message * msg = job._msg();
      uint8 * data;
      uint32 numBytes;
      result._status = Result::FILE_ERROR;
      if (msg->FindDataPointer("data", B_RAW_TYPE, (void **) &data, &numBytes) != B_NO_ERROR) return;
      result._numBytes = numBytes;

      if (msg->FindInt32("chk", (int32*)&result._hisChecksum) == B_NO_ERROR)
      {
         result._myChecksum = CalculateChecksum(data, numBytes);
         if (result._myChecksum != result._hisChecksum)
         {
            result._status = Result::BAD_CHECKSUM;
            return;
         }
      }

      // See if the sender has munged the data.  He should only have done this
      // if we asked him to, of course... so hopefully we'll never see
      // unknown munge code here
      int32 mungeMode;
      if (msg->FindInt32("mm", &mungeMode) == B_NO_ERROR)
      {
         if (mungeMode == MUNGE_MODE_XOR) for (uint32 x=0; x<numBytes; x++) data[x] ^= 0xFF;
         else if (mungeMode != MUNGE_MODE_NONE)
         {
            result._status = Result::UNKNOWN_FORMAT;
            return;
         }
      }

      if (job._file->Write(data, numBytes) == (ssize_t) numBytes) result._status = Result::OKAY;
   }

   const BMessenger _replyTo;
   BLocker _workLock;    // held while we use a file
   BLocker _queueLock;   // protects everything below
   Queue<Job> _jobs;
   Queue<Result> _results;
   uint32 _generation;
   bool _failed;
};


ShareFileTransfer ::
ShareFileTransfer(const BDirectory & fileDir, const char * localSessionID, uint64 remoteInstallID, uint64 partialHashSize, uint32 bandwidthLimit) :
   _conn(NULL),
   _dir(fileDir),
   _currentFileSize(-1),
   _currentFileBytesDone(-1),
   _currentFileStartOffset(0),
   _currentFileMaxBytes(-1),
   _diskLooper(NULL),
   _chunkSize(MIN_CHUNK_SIZE),
   _bytesRead(0),
   _nextChunkSize(0),
   _readPending(false),
   _readAtEnd(false),
   _sendWhenRead(false),
   _lastChunkSentAt(0),
   _pendingWrites(0),
   _hasHeldEvent(false),
   _heldEventCode(0),
   _saveLastFileSize(-1),
   _saveLastFileBytesDone(-1),
   _autoRestart(false),
   _mtt(NULL),
   _requireEncryption(false),
   _uploadSession(false),
   _bitmap(NULL),
   _localSessionID(localSessionID),
   _remoteUserName(str(STR_UNKNOWN)),
   _displayRemoteUserName(str(STR_UNKNOWN)),
   _remoteIP(0),
   _isAccepting(false),
   _isAcceptSession(false),
   _isConnecting(false),
   _isConnected(false),
   _isWaitingOnLocal(true),
   _isWaitingOnRemote(false),
   _wasConnected(false),
   _errorOccurred(false),
   _isFinished(false),
   _triedConnectBackFallback(false),
   _currentFileIndex(0),
   _currentFileIsPartial(false),
   _origFileSetSize(0),
   _animShift(0.0f),
   _lastTransferTime(system_time()),
   _shutdownFlag(false),
   _beginTransferEnabled(true),
   _uploadWaitingForSendToFinish(false),
   _mungeMode(MUNGE_MODE_NONE),  // by default, we don't do munging.  Only if the other guy asks for it.
   _remoteInstallID(remoteInstallID),
   _partialHashSize(partialHashSize),
   _bandwidthLimit(bandwidthLimit),
   _lastRefreshTime(0),
   _restartingForSegments(false),
   _joining(false),
   _rateOffset(0),
   _rateSince(0),
   _limitDivisor(1),
   _isHelper(false),
   _helperOf(NULL),
   _segmentStart(0),
   _segmentLength(0),
   _closeAfterMD5(false),
   _banEndTime(0)
{
   // Give the row a sensible height up front.  Update() recomputes it from the list's font,
   // but it isn't always called (e.g. transfers restored before the window is attached, or
   // a list hosted inside the layout kit), and a zero-height row makes an active download --
   // name and progress bar -- invisible.
   font_height fh;
   be_plain_font->GetHeight(&fh);
   const float th = fh.ascent + fh.descent + fh.leading;
   SetHeight(3.0f*th + 4.0f);
}

ShareFileTransfer ::
~ShareFileTransfer()
{
   _shutdownFlag = true;  // get all child loopers to stop immediately
   if (_diskLooper)
   {
      _diskLooper->Cancel();
      if (_diskLooper->Lock()) _diskLooper->Quit();
   }
   StopHelpers();
   if (_helperOf)
   {
      _currentFile.Unset();
      _helperOf->HelperGone(this);
   }
   ReleasePartialFiles();

   // Clean up any MD5 loopers still in progress
   {
      HashtableIterator<MD5Looper *, String> fileIter = _fileMD5Loopers.GetIterator();
      MD5Looper * next;
      while(fileIter.GetNextKey(next) == B_NO_ERROR) if (next->Lock()) next->Quit();
   }
   HashtableIterator<MD5Looper *, bool> iter = _md5Loopers.GetIterator();
   MD5Looper * next;
   while(iter.GetNextKey(next) == B_NO_ERROR) if (next->Lock()) next->Quit();

   if (_mtt) 
   {
      _mtt->ShutdownInternalThread();
      delete _mtt;
   }
}

void ShareFileTransfer :: SaveToArchive(BMessage & archive) const
{
   archive.AddInt64("lastfilesize", _saveLastFileSize);
   archive.AddInt64("lastfilebytesdone", _saveLastFileBytesDone);
   if (_joinedFile.HasChars())
   {
      archive.AddString("joinedfile", _joinedFile());
      archive.AddString("joinedmd5", _joinedMD5());
   }

   archive.AddInt32("bandwidthlimit", _bandwidthLimit);
   archive.AddInt64("remoteinstallid", (int64)_remoteInstallID);
   archive.AddInt64("partialhashsize", (int64)_partialHashSize);
   archive.AddString("remoteusername", _remoteUserName());
   archive.AddBool("acceptsession", _isAcceptSession);
   // Remember which server this transfer's peer was on (by name: connIDs are
   // not stable across restarts), so the restore can pick the right connection.
   archive.AddString("server", _conn ? _conn->GetServerName()() : "");

   HashtableIterator<String, OffsetAndPath> iter = _origFileSet.GetIterator();
   const String * nextKey;
   const OffsetAndPath * nextValue;
   while((nextKey = iter.GetNextKey())&&(nextValue = iter.GetNextValue()))
   {
      archive.AddString("file", nextKey->Cstr());
      BMessage oapMsg;
      nextValue->SaveToArchive(oapMsg);
      archive.AddMessage("oap", &oapMsg);
      const String * partialName = _partialNames.Get(*nextKey);
      archive.AddString("partial", partialName ? partialName->Cstr() : "");
   }
}

void ShareFileTransfer :: SetFromArchive(const BMessage & archive)
{
   _origFileSet.Clear();
   _partialNames.Clear();
   _errorOccurred = true;

   if (archive.FindInt64("lastfilesize",      &_saveLastFileSize)       != B_NO_ERROR) _saveLastFileSize  = -1;
   if (archive.FindInt64("lastfilebytesdone", &_saveLastFileBytesDone)  != B_NO_ERROR) _saveLastFileBytesDone = -1;
   if (archive.FindInt32("bandwidthlimit",   (int32*)&_bandwidthLimit)  != B_NO_ERROR) _bandwidthLimit    = 0;
   if (archive.FindBool("acceptsession",     &_isAcceptSession)         != B_NO_ERROR) _isAcceptSession   = false;
   if (archive.FindInt64("partialhashsize",  (int64*)&_partialHashSize) != B_NO_ERROR) _partialHashSize   = 0;
   if (archive.FindInt64("remoteinstallid",  (int64*)&_remoteInstallID) != B_NO_ERROR) _remoteInstallID   = 0;
   const char * temp;
   if (archive.FindString("joinedfile", &temp) == B_NO_ERROR) _joinedFile = temp;
   if (archive.FindString("joinedmd5",  &temp) == B_NO_ERROR) _joinedMD5  = temp;
   _remoteUserName = (archive.FindString("remoteusername", &temp) == B_NO_ERROR) ? temp : str(STR_UNKNOWN);
   _displayRemoteUserName = SubstituteLabelledURLs(_remoteUserName).Trim();

   const char * nextFile;
   for (int i=0; archive.FindString("file", i, &nextFile) == B_NO_ERROR; i++)
   {
      BMessage msg;
      if (archive.FindMessage("oap", i, &msg) == B_NO_ERROR)
      {
         OffsetAndPath oap;
         oap.SetFromArchive(msg);
         _origFileSet.Put(nextFile, oap);

         const char * partialName;
         if ((archive.FindString("partial", i, &partialName) == B_NO_ERROR)&&(partialName[0])) _partialNames.Put(nextFile, partialName);
      }
   }
   _displayFileSet = _origFileSet;
}

void
ShareFileTransfer ::
SetBandwidthLimit(uint32 limit)
{
   if (_bandwidthLimit != limit)
   {
      _bandwidthLimit = limit;
      ApplySessionLimit();
      for (uint32 i=0; i<_segments.GetNumItems(); i++) if (_segments[i]._helper) _segments[i]._helper->SetBandwidthLimit(limit);
   }
}

void
ShareFileTransfer ::
SetLimitDivisor(uint32 divisor)
{
   if (_limitDivisor != divisor)
   {
      _limitDivisor = divisor;
      if (_bandwidthLimit > 0) ApplySessionLimit();
   }
}

void
ShareFileTransfer ::
ApplySessionLimit()
{
   if (_mtt)
   {
      const uint32 limit = GetSessionLimit();
      AbstractSessionIOPolicyRef pref;
      if (limit > 0) pref.SetRef(new RateLimitSessionIOPolicy(limit));
      if (_uploadSession) _mtt->SetNewOutputPolicy(pref);
                     else _mtt->SetNewInputPolicy(pref);
   }
}

void 
ShareFileTransfer::
AddRequestedFileName(const char * fileName, off_t optStartByte, const char * path, BPoint *point, off_t maxBytes)
{
   String s(fileName);
   OffsetAndPath oap(optStartByte, path, maxBytes);
   _origFileSet.Put(s, oap);
   _displayFileSet.Put(s, oap);
   _fileSet.Put(s, oap);
   if (point) _pointSet.Put(s, *point);
}

void
ShareFileTransfer ::
BindConnToRemoteSession()
{
   // Inbound sessions are created before the peer has identified itself, so they
   // start out bound to the primary connection.  Now that we know the peer's
   // session ID, bind to the connection that actually has that user (no-op when
   // the lookup fails or with a single connection).
   ServerConnection * conn = ((ShareWindow*)Looper())->FindConnectionForSessionID(_remoteSessionID());
   if (conn) _conn = conn;
}

void
ShareFileTransfer ::
UpdateRemoteUserName()
{
   const char * name = ((ShareWindow*)Looper())->GetUserNameBySessionID(_conn, _remoteSessionID());
   if (name) 
   {
      _remoteUserName = name;
      _displayRemoteUserName = SubstituteLabelledURLs(_remoteUserName).Trim();
   }
}

status_t 
ShareFileTransfer::
InitConnectSession(const char * hostName, uint16 port, uint32 remoteIP, const char * remoteSessionID)
{
   _banEndTime = 0;
   _isAcceptSession = false;
   _remoteHostName = hostName;
   _remotePort = port;
   _remoteIP = remoteIP;
   _remoteSessionID = remoteSessionID;
   UpdateRemoteUserName();
   _origFileSetSize = _origFileSet.GetNumItems();
   _fileSet = _origFileSet;
   _fileSetIter = _fileSet.GetIterator();
   _currentFileBytesDone = _currentFileSize = -1;
   _transferStamps.Clear();
   _uploadSession = (_origFileSetSize == 0);
   if (_uploadSession) ((ShareWindow*)Looper())->DoBeep(SYSTEM_SOUND_UPLOAD_STARTED);

   CancelDiskAccess();   // whatever is left is of the previous connection

   BMessenger toMe(this);
   if (_mtt)
   {
      _mtt->ShutdownInternalThread();
      delete _mtt;  // just in case there is an old one around for some reason
   }
   _mtt = new BMessageTransceiverThread(toMe);
   _security.SetRef(new TransferSecurityState);
   return B_NO_ERROR;
}

status_t
ShareFileTransfer ::
InitAcceptSession(const char * remoteSessionID)
{
   _banEndTime = 0;
   _isAccepting = _isAcceptSession = true;
   _remoteSessionID = remoteSessionID;
   UpdateRemoteUserName();
   _origFileSetSize = _origFileSet.GetNumItems();
   _fileSet = _origFileSet;
   _fileSetIter = _fileSet.GetIterator();
   _currentFileBytesDone = _currentFileSize = -1;
   _transferStamps.Clear();
   _uploadSession = (_origFileSetSize == 0);
   if (_uploadSession) ((ShareWindow*)Looper())->DoBeep(SYSTEM_SOUND_UPLOAD_STARTED);

   CancelDiskAccess();   // whatever is left is of the previous connection

   BMessenger toMe(this);
   if (_mtt)
   {
      _mtt->ShutdownInternalThread();
      delete _mtt;  // just in case there is an old one around for some reason
   }
   _mtt = new BMessageTransceiverThread(toMe);
   _security.SetRef(new TransferSecurityState);

   // First try the "standard" ports (to satisfy those firewall-configging guys),
   // if none of those are available, we'll use any old port.
   ThreadWorkerSessionFactoryRef factoryRef = CreateReceivingSessionFactory(_peerKeyFingerprint, _security);  // we only ever accept connections to download something
   status_t ret = B_ERROR;
   for (int i=DEFAULT_LISTEN_PORT; i<=DEFAULT_LISTEN_PORT+LISTEN_PORT_RANGE; i++)
   {
      // MUSCLE 6.11: the bound port is returned via the optRetPort out-param
      // (ReflectSessionFactory::GetPort() no longer exists).
      uint16 boundPort = 0;
      if ((ret = _mtt->PutAcceptFactory(((i<DEFAULT_LISTEN_PORT+LISTEN_PORT_RANGE)?i:0), factoryRef, invalidIP, &boundPort)) == B_NO_ERROR)
      {
         _acceptingOn = boundPort;
         ret = _mtt->StartInternalThread();
         break;
      }
   }

   if (ret == B_NO_ERROR) _isAccepting = true;
   UpdateTransferTime();  // enable inactivity timeout when waiting for a connection
   return ret;
}


status_t 
ShareFileTransfer::
InitSocketUploadSession(const ConstSocketRef & socket, uint32 remoteIP, bool sendQueuedNotify)
{
   _isAcceptSession = false;
   _remoteIP = remoteIP;

   _isConnected = _uploadSession = true;
   _banEndTime = 0;

   ((ShareWindow*)Looper())->DoBeep(SYSTEM_SOUND_UPLOAD_STARTED);
   _origFileSetSize = -1;  // we'll know this when we get the TRANSFER_COMMAND_FILE_LIST message

   CancelDiskAccess();   // whatever is left is of the previous connection

   BMessenger toMe(this);

   if (_mtt)
   {
      _mtt->ShutdownInternalThread();
      delete _mtt;  // just in case there is an old one around for some reason
   }
   _mtt = new BMessageTransceiverThread(toMe);
   _security.SetRef(new TransferSecurityState);
   status_t ret = (_mtt->AddNewSession(socket, GetTransferSessionRef()) == B_NO_ERROR) ? _mtt->StartInternalThread() : B_ERROR;
   if ((ret == B_NO_ERROR)&&(sendQueuedNotify)) SendNotifyQueuedMessage();
   return ret;
}

ThreadWorkerSessionRef
ShareFileTransfer :: GetTransferSessionRef() const
{
   ThreadWorkerSessionRef workerRef = _uploadSession ? CreateSendingSession(_requireEncryption, _security) : CreateReceivingSession(_peerKeyFingerprint, _security);
   if (GetSessionLimit() > 0)
   {
      AbstractSessionIOPolicyRef pref(new RateLimitSessionIOPolicy(GetSessionLimit()));
      if (_uploadSession) workerRef()->SetOutputPolicy(pref);
                     else workerRef()->SetInputPolicy(pref);
   }
   return workerRef;
}

void
ShareFileTransfer ::
SendNotifyQueuedMessage()
{
   MessageRef notifyMsg = GetMessageFromPool(TRANSFER_COMMAND_NOTIFY_QUEUED);
   if (notifyMsg())
   {
      if (_mtt) _mtt->SendMessageToSessions(notifyMsg);
      ResetTransferTime(); // don't timeout if he's queued, in this case it's okay that the connection is idle
   }
}


void 
ShareFileTransfer::
MessageReceived(BMessage * msg)
{
   switch(msg->what)
   {
      case TRANSFER_COMMAND_MD5_RECV_READ_DONE:
      {
         UpdateTransferTime();  // now the clock starts ticking again...
         MD5Looper * looper;
         if ((msg->FindPointer("from", (void **) &looper) == B_NO_ERROR)&&(_md5Loopers.Remove(looper) == B_NO_ERROR))
         {
            MessageRef msgRef;
            msgRef = looper->GetMessageRef();
            if (looper->Lock()) looper->Quit();

            Message * pmsg = msgRef();
            const char * nextFile; 
            for (int i=0; (pmsg->FindString("files", i, &nextFile) == B_NO_ERROR); i++)
            {
               String nextPath;
               if (pmsg->FindString("beshare:Path", i, nextPath) == B_NO_ERROR) CheckPath(nextPath); 

               uint64 offset = 0LL;
               (void) pmsg->FindInt64("offsets", i, (int64*) &offset);
               // Optional byte-range length (resume/swarming): if present, serve at most this
               // many bytes from (offset) instead of to end-of-file.  Absent => whole rest of file.
               int64 maxBytes = -1;
               (void) pmsg->FindInt64("maxbytes", i, &maxBytes);
               AddRequestedFileName(nextFile, offset, nextPath(), NULL, (off_t)maxBytes);
               bool wantMD5;
               OffsetAndPath * oap = _fileSet.Get(nextFile);
               if ((oap)&&(pmsg->FindBool("wantmd5", i, &wantMD5) == B_NO_ERROR)) oap->_wantMD5 = wantMD5;
            }

            int numFiles = _fileSet.GetNumItems();
            if (numFiles > 0) 
            {
               _origFileSetSize = numFiles;
               _fileSetIter = _fileSet.GetIterator();
               ((ShareWindow*)Looper())->RefreshTransferItem(this);
               ((ShareWindow*)Looper())->DequeueTransferSessions();   
               DoUpload();
            }
            else AbortSession(true);   // he's gotta ask for something, otherwise why did he connect?
         }
      }
      break;

      case TRANSFER_COMMAND_MD5_SEND_READ_DONE:
      {
         UpdateTransferTime();  // now the clock starts ticking again...
         MD5Looper * looper;
         if ((msg->FindPointer("from", (void **) &looper) == B_NO_ERROR)&&(_md5Loopers.Remove(looper) == B_NO_ERROR))
         {
            MessageRef msgRef;
            msgRef = looper->GetMessageRef();
            if (looper->Lock()) looper->Quit();
            if (_mtt) _mtt->SendMessageToSessions(msgRef);
            ((ShareWindow*)Looper())->RefreshTransferItem(this);
            ((ShareWindow*)Looper())->DequeueTransferSessions();    // in case the resume changed our sort position
         }
      }
      break;

      case TRANSFER_COMMAND_DISK_ACCESS_DONE:
         HandleDiskResults();
      break;

      case TRANSFER_COMMAND_CHECK_HELPERS:
         CheckHelpers();
      break;

      case TRANSFER_COMMAND_FILE_MD5_DONE:
      {
         MD5Looper * looper;
         String fileName;
         if ((msg->FindPointer("from", (void **) &looper) == B_NO_ERROR)&&(_fileMD5Loopers.Remove(looper, fileName) == B_NO_ERROR))
         {
            const String md5 = static_cast<FileMD5Looper *>(looper)->GetMD5();
            if (looper->Lock()) looper->Quit();

            if (_uploadSession)
            {
               if (_mtt == NULL) break;

               MessageRef md5Msg = GetMessageFromPool(TRANSFER_COMMAND_FILE_MD5);
               if ((md5Msg())&&(md5.HasChars()))
               {
                  md5Msg()->AddString("beshare:File Name", fileName);
                  md5Msg()->AddString("md5", md5);
                  _mtt->SendMessageToSessions(md5Msg);
               }
               if ((_closeAfterMD5)&&(_fileMD5Loopers.IsEmpty()))
               {
                  _closeAfterMD5 = false;
                  _uploadWaitingForSendToFinish = true;
                  _mtt->RequestOutputQueuesDrainedNotification(MessageRef());
                  UpdateTransferTime();
               }
            }
            else if ((_joining)&&(fileName == _currentRemoteName)) FileVerified(md5);
         }
      }
      break;

      case MUSCLE_THREAD_SIGNAL:
      {
         if (_mtt)
         {
            uint32 code;
            MessageRef next;
            while((_mtt)&&(GetNextTransceiverEvent(code, next) == B_NO_ERROR))
            {
               switch(code)
               {
                  case MTT_EVENT_SESSION_ACCEPTED:
                     _mtt->RemoveAcceptFactory(0);  // now that we have our connection, no need for the factory!
                     // fall thru!
                  case MTT_EVENT_SESSION_CONNECTED:
                  {
                     _isConnecting = false;
                     _isConnected = _wasConnected = true;
                     if (_mtt)  // paranoia
                     {
                        if (_uploadSession)
                        {
                           if (_isWaitingOnLocal) SendNotifyQueuedMessage();
                        }
                        else
                        {
                           // Tell the remote BeShare connection who we are (this is redundant with the
                           // info from the FILE_LIST message, but since the FILE_LIST message can take
                           // a fairly long time to generate, this will let the remote user know who
                           // we are in the meantime)
                           MessageRef idRef = GetMessageFromPool(TRANSFER_COMMAND_PEER_ID);
                           if (idRef())
                           {
                              idRef()->AddString("beshare:FromSession", _localSessionID);
                              String localUserName; ((ShareWindow *)Looper())->GetLocalUserName(localUserName);
                              idRef()->AddString("beshare:FromUserName", localUserName);
                              _mtt->SendMessageToSessions(idRef);
                           }

                           // Tell the remote BeShare connection what files we want from him
                           MessageRef fileRequest = GetMessageFromPool(TRANSFER_COMMAND_FILE_LIST);
                           if (fileRequest())
                           {
                              // yes, here too!  (For backwards compatibility)
                              fileRequest()->AddString("beshare:FromSession", _localSessionID);

                              String localUserName; ((ShareWindow *)Looper())->GetLocalUserName(localUserName);
                              fileRequest()->AddString("beshare:FromUserName", localUserName);
                              fileRequest()->AddInt32("mm", MUNGE_MODE_XOR);  // let him know we prefer XOR munging, if he can do that

                              // Reading files and calculating md5 hashes could take a long time if there are lots of files, 
                              // or the files are big, so I'll do it all in a background thread instead.
                              if (_isHelper == false) ClaimPartialFiles();
                              MD5Looper * md5Looper = new MD5SendLooper(_fileSet, _partialNames, _dir, _partialHashSize);
                              if (md5Looper->StartProcessing(TRANSFER_COMMAND_MD5_SEND_READ_DONE, fileRequest, BMessenger(this), &_shutdownFlag) == B_NO_ERROR) 
                              {
                                 _md5Loopers.Put(md5Looper, true);
                                 ResetTransferTime();  // don't kill us due to inactivity while we're checksumming!
                                 ((ShareWindow*)Looper())->RefreshTransferItem(this);
                              }
                              else 
                              {
                                 delete md5Looper;  // ???
                                 AbortSession(true);
                              }
                           }
                           else AbortSession(true);
                        }
                     }
                     ((ShareWindow*)Looper())->FileTransferConnected(this);
                  }
                  break;

                  case MTT_EVENT_SESSION_DISCONNECTED:
                  {
                     if (_isHelper)
                     {
                        AbortSession(false, true);
                        break;
                     }

                     CancelDiskAccess();
                     _currentFile.Unset();  // to free up the file descriptor
                     if ((_security())&&(_security()->Get() == TransferSecurityState::REFUSED))
                     {
                        String errStr(str(_uploadSession ? STR_REFUSED_UNENCRYPTED_UPLOAD : STR_WRONG_ENCRYPTION_KEY));
                        errStr += _uploadSession ? Inet_NtoA(_remoteIP) : _displayRemoteUserName;
                        ((ShareWindow*)Looper())->LogMessage(LOG_ERROR_MESSAGE, errStr());
                        _autoRestart = false;  // it would only happen again
                     }
                     StopHelpers();
                     ReleasePartialFiles();
                     _shutdownFlag = true;  // no sense reading any more md5 data if we're no longer connected!
                     _isFinished = true;
                     _isConnecting = _isConnected = _isAccepting = _isWaitingOnLocal = _isWaitingOnRemote = false;
                     if ((_currentFileBytesDone < _currentFileSize)||(_currentFileIndex < _origFileSetSize)) _errorOccurred = true;
                     else
                     {
                        _autoRestart = false; // no need to restart, we're done
                        if (_uploadSession == false) DownloadsFinished();
                     }

                     // Our outgoing connection to a supposedly non-firewalled peer never came
                     // up: his advertised address may be wrong (stale mapping, CGNAT, broken
                     // port forwarding).  Ask the window to retry this download once in
                     // accept/connect-back mode; deferred via message because our caller
                     // still needs to tear down the old _mtt below.  (User-initiated aborts
                     // go through AbortSession() directly and never reach this event.)
                     const bool retryViaConnectBack = ((_errorOccurred)&&(_uploadSession == false)&&
                                                       (_wasConnected == false)&&(_isAcceptSession == false)&&
                                                       (_triedConnectBackFallback == false));
                     if (retryViaConnectBack)
                     {
                        _triedConnectBackFallback = true;
                        BMessage retryMsg(ShareWindow::SHAREWINDOW_COMMAND_RETRY_VIA_CONNECT_BACK);
                        retryMsg.AddPointer("who", this);
                        Looper()->PostMessage(&retryMsg);
                     }
                     else if ((_errorOccurred)&&(_uploadSession == false)&&(_autoRestart == false)&&
                              ((_security() == NULL)||(_security()->Get() != TransferSecurityState::REFUSED)))
                     {
                        BMessage retryMsg(ShareWindow::SHAREWINDOW_COMMAND_RETRY_IF_SENDER_IS_BACK);
                        retryMsg.AddPointer("who", this);
                        Looper()->PostMessage(&retryMsg);
                     }

                     if ((_autoRestart == false)&&(retryViaConnectBack == false)) ((ShareWindow*)Looper())->FileTransferDisconnected(this);
                     if (_mtt)
                     {
                        _mtt->ShutdownInternalThread();
                        delete _mtt;  // might as well get rid of it, it's useless now
                        _mtt = NULL;
                     }
                     ResetTransferTime();
               
                     if (_autoRestart)
                     {
                        _autoRestart = false;
                        RestartSession();
                        ((ShareWindow*)Looper())->DequeueTransferSessions();   
                     }
                  }
                  break;

                  case MTT_EVENT_INCOMING_MESSAGE:
                     MessageReceived(next);
                  break;

                  case MTT_EVENT_OUTPUT_QUEUES_DRAINED:
                     if (_uploadSession) 
                     {
                        if (_uploadWaitingForSendToFinish) 
                        {
                           AbortSession(false);
                           ((ShareWindow*)Looper())->DoBeep(SYSTEM_SOUND_UPLOAD_FINISHED);
                        }
                        else
                        {
                           AdjustChunkSize();
                           DoUpload();
                        }
                     }
                  break;
               }
            }
         }
      }
      break;            
   }
}

void
ShareFileTransfer :: DoUpload()
{
   // This silly hack is done because the previous solution,
   // wherein DoUpload() would recurse, could cause DoUpload()
   // to overload the stack frame and crash under some circumstances.
   // Doing it this way ensures the stack won't fill up.
   while(DoUploadAux()) {/* empty */}
}

bool
ShareFileTransfer ::
DoUploadAux()
{
   if (_isWaitingOnLocal) return false;   // not yet!

   if (_mtt)
   {
      if (_currentFileBytesDone >= 0)
      {
         if (_nextChunk())
         {
            UpdateTransferTime();  // postpone the moribund-connection-reaper, since we're uploading some now

            _transferStamps.AddTail(TransferStamp(system_time(), _nextChunkSize));
            if (_transferStamps.GetNumItems() > MAX_TRANSFER_STAMP_QUEUE_SIZE) _transferStamps.RemoveHead();

            _mtt->SendMessageToSessions(_nextChunk);
            _mtt->RequestOutputQueuesDrainedNotification(MessageRef());  // so we will know when it has been sent
            _lastChunkSentAt = system_time();
            _currentFileBytesDone += _nextChunkSize;
            _saveLastFileBytesDone = _currentFileBytesDone;
            ((ShareWindow*)Looper())->AddToTransferCounts(true, (uint32) _nextChunkSize);
            if (OnceEvery(OPTIONAL_REFRESH_INTERVAL, _lastRefreshTime)) ((ShareWindow *)Looper())->RefreshTransferItem(this);

            _nextChunk.Reset();
            if (ReadNextChunk() != B_NO_ERROR) AbortSession(true);  // have it ready when this one has been sent
            return false;
         }

         if (_readPending)
         {
            _sendWhenRead = true;
            return false;
         }

         if (_readAtEnd)
         {
            // move to the next file
            _currentFileBytesDone = _currentFileSize = -1;
            return true;
         }

         _sendWhenRead = true;
         if (ReadNextChunk() != B_NO_ERROR)
         {
            AbortSession(true);
            return false;
         }
         if (_readPending) return false;
         _sendWhenRead = false;
         return true;   // nothing left to read
      }
      else 
      {
         String userString(str(STR_USER_NUMBER));
         userString += _remoteSessionID;
         if ((_remoteUserName.Length() > 0)&&(_remoteUserName[0]))
         {
            userString += str(STR_AKA);
            userString += _remoteUserName;
            userString += ")";
         }

         if (_currentFileName.Length() > 0)
         {
            String finishedDownloading = userString;
            finishedDownloading += str(STR_HAS_FINISHED_DOWNLOADING);
            finishedDownloading += _currentFileName;
            ((ShareWindow*)Looper())->LogMessage(LOG_UPLOAD_EVENT_MESSAGE, finishedDownloading());
         }

         // Get the next file from our send list
         if (_fileSetIter.GetNextKey(_currentFileName) == B_NO_ERROR)
         {
            const OffsetAndPath * value = _fileSetIter.GetNextValue();
            _saveLastFileBytesDone = _currentFileBytesDone = value->_offset;  // get the starting byte to read from...
            _currentFileStartOffset = value->_offset;   // remember it so we can bound a byte-range request
            _currentFileMaxBytes    = value->_maxBytes; // -1 = send to EOF; >=0 = send at most this many bytes
            _bytesRead              = 0;
            _readAtEnd              = false;
            _currentFileEntry = ((ShareWindow*)Looper())->FindSharedFile(_currentFileName());
            CancelDiskAccess();
            if (_currentFile.SetTo(&_currentFileEntry, B_READ_ONLY) == B_NO_ERROR)
            {
               MessageRef header = GetMessageFromPool(TRANSFER_COMMAND_FILE_HEADER);
               if ((header())&&
                   (_currentFile.GetSize(&_currentFileSize) == B_NO_ERROR) &&
                   (_currentFile.Seek(_currentFileBytesDone, SEEK_SET) == _currentFileBytesDone))
               {
                  _saveLastFileSize = _currentFileSize;
                  _currentFileIndex++;

                  String isDownloading = userString;
                  isDownloading += str(STR_IS_DOWNLOADING);
                  isDownloading += _currentFileName;
                  ((ShareWindow*)Looper())->LogMessage(LOG_UPLOAD_EVENT_MESSAGE, isDownloading());

                  header()->AddString("beshare:File Name", _currentFileName());
                  header()->AddInt64("beshare:File Size", _currentFileSize);
                  header()->AddString("beshare:FromSession", _localSessionID);
                  header()->AddString("beshare:Path", value->_path);
                  if (_currentFileBytesDone > 0LL) header()->AddInt64("beshare:StartOffset", _currentFileBytesDone);  // resume-download mode!
                  if (_currentFileMaxBytes >= 0LL) header()->AddInt64("beshare:SendLength", _currentFileMaxBytes);   // byte-range mode: only this many bytes from the offset are coming

                  char attrName[B_ATTR_NAME_LENGTH];
                  BNodeInfo ni(&_currentFile);
                  if ((ni.InitCheck() == B_NO_ERROR)&&(ni.GetType(attrName) == B_NO_ERROR))
                  {
                     header()->AddString("beshare:Kind", attrName);
                     _bitmap = ((ShareWindow*)Looper())->GetBitmap(attrName);
                  }
                  else _bitmap = ((ShareWindow*)Looper())->GetBitmap(NULL); 

                  while(_currentFile.GetNextAttrName(attrName) == B_NO_ERROR)
                  {
                     struct attr_info attrInfo;
                     if ((_currentFile.GetAttrInfo(attrName, &attrInfo) == B_NO_ERROR)&&(attrInfo.size > 0))
                     {
                        char * attrData = new char[attrInfo.size];
                        if (_currentFile.ReadAttr(attrName, attrInfo.type, 0L, attrData, attrInfo.size) == attrInfo.size) {
                            if (attrInfo.type == B_MESSAGE_TYPE) {
                                BMessage bmsg;
                                bmsg.Unflatten(attrData);
                                Message mmsg;
                                ConvertFromBMessage(bmsg, mmsg);
                                (void)  header()->AddMessage(attrName, mmsg);
                            }
                            else
                                (void) header()->AddData(attrName, attrInfo.type, attrData, attrInfo.size);
                        }
                        delete [] attrData;
                     }
                  }

                  ((ShareWindow*)Looper())->RefreshTransferItem(this);

                  _mtt->SendMessageToSessions(header);
                  if (value->_wantMD5) (void) StartFileMD5(_currentFileEntry, _currentFileName);
               }
               return true;
            }
         }
         else if (_fileMD5Loopers.HasItems())
         {
            _closeAfterMD5 = true;
            ResetTransferTime();   // this may take a while
         }
         else
         {
            _uploadWaitingForSendToFinish = true;
            _mtt->RequestOutputQueuesDrainedNotification(MessageRef());  // so we will know when it has been sent
         }
         return false;
      }
   }

   // If we got here, there was an error
   AbortSession(true);
   return false;
}


static const uint64 BESHARE_UNKNOWN_BAN_TIME_LEFT = (uint64)-2;

void 
ShareFileTransfer ::
MessageReceived(const MessageRef & msgRef)
{
   Message * msg = msgRef.GetItemPointer();
   UpdateTransferTime();  // postpone the reaper, since we've got some activity
   switch(msg->what)
   {
      case TRANSFER_COMMAND_REJECTED:
      {
         uint64 timeLeft = BESHARE_UNKNOWN_BAN_TIME_LEFT;  // for backwards compatibility
         (void) msg->FindInt64("timeleft", (int64*)&timeLeft);
         TransferCallbackRejected(timeLeft);
      }
      break;

      case TRANSFER_COMMAND_NOTIFY_QUEUED:
         if (_uploadSession == false) 
         {
            _isWaitingOnRemote = true;
            _transferStamps.Clear();
            ((ShareWindow *)Looper())->RefreshTransferItem(this);
            ResetTransferTime(); // If we're queued, don't timeout, as we may not be getting data for a long time anyway
         }
      break;

      // Received from 2.07+ clients first, to establish who they are right away so we don't have to wait for long md5 hashes
      case TRANSFER_COMMAND_PEER_ID:
      {
         if (msg->FindString("beshare:FromUserName", _remoteUserName) == B_NO_ERROR) _displayRemoteUserName = SubstituteLabelledURLs(_remoteUserName).Trim();
         if (msg->FindString("beshare:FromSession", _remoteSessionID) == B_NO_ERROR)
         {
            BindConnToRemoteSession();
            UpdateRemoteUserName();
         }
         ((ShareWindow*)Looper())->RefreshTransferItem(this);
      }
      break;

      // Received when the remote peer wishes to tell us what files he wants to download from us
      case TRANSFER_COMMAND_FILE_LIST:
      {
         const char * file;
         if ((_uploadSession)&&(msg->FindString("files", &file) == B_NO_ERROR))  // make sure he's asking for at least one file
         {
            // Find out what his munging preference is (if any)
            int32 mm;
            if (msg->FindInt32("mm", &mm) == B_NO_ERROR) _mungeMode = mm;

            // This is used just as a backup, in case the session ID wasn't sent, or is unknown
            if (msg->FindString("beshare:FromUserName", _remoteUserName) == B_NO_ERROR) _displayRemoteUserName = SubstituteLabelledURLs(_remoteUserName).Trim();

            if (msg->FindString("beshare:FromSession", _remoteSessionID) == B_NO_ERROR)
            {
               BindConnToRemoteSession();
               UpdateRemoteUserName();
            }

            // If we are currently scanning files, then our file list may not be complete yet;  in that case
            // we will defer the processing of this Message until the scan has finished!
            _saveFileListMessage = msgRef;
            if (((ShareWindow *)Looper())->IsScanningShares()) SendNotifyQueuedMessage();  // so they know they are waiting for us to get done...
                                                          else SharesScanComplete();

            // in case our session ID allows us to start...
            ((ShareWindow*)Looper())->DequeueTransferSessions();
         }
         else AbortSession(true);  // you're going the wrong way buddy!
      }
      break;      

      // When downloading, this indicates the start of the next incoming file
      case TRANSFER_COMMAND_FILE_HEADER:
      {
         String prevFile(_currentRemoteName);
         OffsetAndPath requested;
         String old(_remoteSessionID);
         if ((_uploadSession == false)                                             &&
             (msg->FindString("beshare:File Name", _currentFileName) == B_NO_ERROR)&&
             (msg->FindInt64("beshare:File Size", &_currentFileSize) == B_NO_ERROR)&&
             (msg->FindString("beshare:FromSession", _remoteSessionID) == B_NO_ERROR)&&
             (_fileSet.Remove(_currentFileName, requested) == B_NO_ERROR))
         {
            _currentRemoteName = _currentFileName;
            _saveLastFileSize = _currentFileSize;

            // so we won't try to get it again on restart...
            (void) _origFileSet.Remove(prevFile);

            off_t startByte = 0LL;

            BDirectory dlDir(_dir);
            String path(requested._path);  // empty unless the user wants to keep the paths
            CheckPath(path);
            {
               StringTokenizer tok(path(), "/");
               const char * nextPart;
               while((nextPart = tok.GetNextToken()) != NULL)
               {
                  BDirectory subDir(&dlDir, nextPart);
                  if (subDir.InitCheck() == B_NO_ERROR) dlDir = subDir;
                  else
                  {
                     if (dlDir.CreateDirectory(nextPart, &subDir) == B_NO_ERROR) dlDir = subDir;
                                                                            else printf("Error creating subdirectory [%s]!\n", nextPart);
                  }
               }
            }

            if (msg->FindInt64("beshare:StartOffset", &startByte) != B_NO_ERROR) startByte = 0LL;
            _saveLastFileBytesDone = startByte;

            if (_isHelper)
            {
               // We need our part twice for a moment, when it is appended
               const bool okay = ((_helperOf)&&(startByte == _segmentStart)&&(_helperOf->_segments.HasItems())&&(_currentFileSize == _helperOf->_segments.Tail()._start+_helperOf->_segments.Tail()._length)&&
                                  (HasRoomFor(dlDir, (_currentFileSize-_helperOf->_currentFileBytesDone)+_segmentLength))&&
                                  (OpenSegmentFile(dlDir, path) == B_NO_ERROR));
               _currentFileSize = _saveLastFileSize = _segmentLength;
               _currentFileBytesDone = _saveLastFileBytesDone = 0;
               if (okay == false)
               {
                  AbortSession(true, true);
                  break;
               }
               _isWaitingOnRemote = false;
               UpdateRemoteUserName();
               _currentFileIndex++;
               _rateOffset = 0;
               _rateSince  = system_time();
               ((ShareWindow*)Looper())->RefreshTransferItem(this);
               break;
            }

            // After a restart, we go on with what our helpers have.  In any other case, they are of no use anymore.
            _currentFileMD5.Clear();
            if ((startByte == 0)||(_segments.IsEmpty())||(_segments.Tail()._start+_segments.Tail()._length != _currentFileSize)||(prevFile.HasChars())) StopHelpers();
            if ((startByte == 0)&&(HasJoined())) _joinedFile.Clear();

            if (HasRoomFor(dlDir, _currentFileSize-startByte) == false)
            {
               String errStr(str(STR_NOT_ENOUGH_DISK_SPACE));
               errStr += _currentFileName;
               ((ShareWindow*)Looper())->LogMessage(LOG_ERROR_MESSAGE, errStr());
               AbortSession(true, true);  // trying again at once wouldn't help
               break;
            }

            if (OpenDownloadFile(dlDir, path, startByte) == B_NO_ERROR)
            {
               // First thing we need to do after creating the file is set its poseinfo-attribute,
               // otherwise Tracker won't show it in the right location
               struct {
                  bool hidden;
                  char padding[3];
                  ino_t directory;
                  BPoint point;
               } pinfo;
               pinfo.hidden = false;
               node_ref noderef;
               dlDir.GetNodeRef(&noderef);
               pinfo.directory = noderef.node;
               if (_pointSet.Remove(_currentFileName, pinfo.point) == B_NO_ERROR)
               {
                  // Store the position info, unless the attribute already exists
                  BNode node(&_currentFileEntry);
                  attr_info attrinfo;
                  const char *attrname = B_HOST_IS_LENDIAN?"_trk/pinfo_le":"_trk/pinfo";
                  if (node.GetAttrInfo(attrname, &attrinfo) != B_NO_ERROR)
                  {
                     // Does not exist yet, write it. NOTE: this code does not support
                     // big-endian bfs mounted on x86, or little-endian bfs mounted on PPC
                     (void) node.WriteAttr(attrname, B_RAW_TYPE, 0, &pinfo, sizeof(pinfo));
                  }
               }
               
               _isWaitingOnRemote = false;  // if we're getting data, we must not be waiting anymore!
               UpdateRemoteUserName();
               _currentFileIndex++;
               _saveLastFileBytesDone = _currentFileBytesDone = startByte;
               _rateOffset = startByte;
               _rateSince  = system_time();
               MessageFieldNameIterator iter = msg->GetFieldNameIterator();
               String fieldName;
               while(iter.GetNextFieldName(fieldName) == B_NO_ERROR)
               {
                  if (strncmp(fieldName(), "beshare:", 8))  // don't save our attributes, they aren't necessary
                  {
                     const void * attrData;
                     uint32 attrSize;
                     uint32 c;
                     type_code type;
                     if ((msg->GetInfo(fieldName(), &type, &c)                   == B_NO_ERROR)&&
                         (msg->FindData(fieldName(), type, &attrData, &attrSize) == B_NO_ERROR))
                     {
                        if (type == B_MESSAGE_TYPE) {
                            Message mmsg;
                            msg->FindMessage(fieldName(), mmsg);
                            BMessage bmsg;
                            ConvertToBMessage(mmsg, bmsg);
                            attrSize = bmsg.FlattenedSize();
                            attrData = malloc(attrSize);
                            bmsg.Flatten((char *)attrData, attrSize);
                        }
                        (void)_currentFile.WriteAttr(fieldName(), type, 0, attrData, attrSize);
                        if (type == B_MESSAGE_TYPE) free((void *)attrData);
                    }
                  }
               }

               BNodeInfo ni(&_currentFile);
               const char * mimeString;
               if ((ni.InitCheck() == B_NO_ERROR)&&(msg->FindString("beshare:Kind", &mimeString) == B_NO_ERROR))
               {
                  ni.SetType(mimeString);
                  _bitmap = ((ShareWindow*)Looper())->GetBitmap(mimeString);
               }
               else _bitmap = ((ShareWindow*)Looper())->GetBitmap(NULL);

               if (_currentFileBytesDone >= _currentFileSize) FinishDownloadFile();  // nothing is missing, so no data will follow

               ((ShareWindow*)Looper())->RefreshTransferItem(this);

               // in case our name allows us to start...
               if (old != _remoteSessionID) ((ShareWindow*)Looper())->DequeueTransferSessions();
            }
            else AbortSession(true);
         }
         else AbortSession(true);
      }
      break;

      // When downloading, this is the MD5 of the whole file.  It comes when it has been calculated, that
      // may be before or after the data.
      case TRANSFER_COMMAND_FILE_MD5:
      {
         String fileName, md5;
         if ((_uploadSession == false)&&(msg->FindString("beshare:File Name", fileName) == B_NO_ERROR)&&(fileName == _currentRemoteName)&&
             (msg->FindString("md5", md5) == B_NO_ERROR))
         {
            if (_helperOf)
            {
               const int32 index = _helperOf->GetSegmentOf(this);
               if (index >= 0) _helperOf->_segments[index]._md5 = md5;
               BMessenger(_helperOf).SendMessage(TRANSFER_COMMAND_CHECK_HELPERS);
            }
            else
            {
               _currentFileMD5 = md5;
               CheckHelpers();
            }
         }
      }
      break;

      case TRANSFER_COMMAND_FILE_DATA:
      {
         if ((_uploadSession == false)&&(msg->HasName("data", B_RAW_TYPE)))
         {
            _isWaitingOnRemote = false;  // obviously....
            if (GetDiskLooper()->Write(&_currentFile, msgRef) == B_NO_ERROR) _pendingWrites++;
                                                                         else AbortSession(true);
         }
      }
      break;
   }
}


// Like GetNextEventFromInternalThread(), but leaves the events for later that may only be handled
// when all data that came before them has been written.
status_t
ShareFileTransfer ::
GetNextTransceiverEvent(uint32 & retCode, MessageRef & retMsg)
{
   if (_hasHeldEvent == false)
   {
      if (_pendingWrites >= MAX_PENDING_WRITES) return B_WOULD_BLOCK;
      if (_mtt->GetNextEventFromInternalThread(_heldEventCode, &_heldEvent) < 0) return B_ERROR;
      _hasHeldEvent = true;
   }

   const bool isData = ((_heldEventCode == MTT_EVENT_INCOMING_MESSAGE)&&(_heldEvent())&&(_heldEvent()->what == TRANSFER_COMMAND_FILE_DATA));
   if ((_pendingWrites > 0)&&(isData == false)) return B_WOULD_BLOCK;

   retCode = _heldEventCode;
   retMsg  = _heldEvent;
   _hasHeldEvent = false;
   _heldEvent.Reset();
   return B_NO_ERROR;
}


TransferDiskLooper *
ShareFileTransfer ::
GetDiskLooper()
{
   if (_diskLooper == NULL)
   {
      _diskLooper = new TransferDiskLooper(BMessenger(this));
      _diskLooper->Run();
   }
   return _diskLooper;
}


// Forgets what is still to be read or written.  Afterwards, nobody but us uses _currentFile.
void
ShareFileTransfer ::
CancelDiskAccess()
{
   if (_diskLooper) _diskLooper->Cancel();
   _pendingWrites = 0;
   _readPending = _sendWhenRead = false;
   _nextChunk.Reset();
   _hasHeldEvent = false;
   _heldEvent.Reset();
}


// Starts to read the next part of the file we are uploading, unless there is nothing left to read.
status_t
ShareFileTransfer ::
ReadNextChunk()
{
   size_t size = _chunkSize;
   if (_currentFileMaxBytes >= 0LL)
   {
      // Don't read past the requested byte-range end (resume/swarming).
      const off_t remaining = _currentFileMaxBytes-_bytesRead;
      if (remaining <= 0)
      {
         _readAtEnd = true;
         return B_NO_ERROR;
      }
      if ((off_t)size > remaining) size = (size_t)remaining;
   }

   const status_t ret = GetDiskLooper()->Read(&_currentFile, size, _mungeMode);
   if (ret == B_NO_ERROR) _readPending = true;
   return ret;
}


// Called when a chunk of our upload is on its way.  Big chunks are faster, but on a slow
// connection the progress would only be updated now and then.
void
ShareFileTransfer ::
AdjustChunkSize()
{
   const bigtime_t elapsed = system_time()-_lastChunkSentAt;
        if ((elapsed < 50000)&&(_chunkSize < MAX_CHUNK_SIZE)) _chunkSize *= 2;
   else if ((elapsed > 500000)&&(_chunkSize > MIN_CHUNK_SIZE)) _chunkSize /= 2;
}


void
ShareFileTransfer ::
HandleDiskResults()
{
   TransferDiskLooper::Result result;
   while((_diskLooper)&&(_diskLooper->GetNextResult(result) == B_NO_ERROR))
   {
      if (result._isRead)
      {
         _readPending = false;
         if (result._status != TransferDiskLooper::Result::OKAY)
         {
            AbortSession(true);
            return;
         }

         if (result._numBytes > 0)
         {
            _nextChunk = result._msg;
            _nextChunkSize = result._numBytes;
            _bytesRead += result._numBytes;
         }
         else _readAtEnd = true;

         if (_sendWhenRead)
         {
            _sendWhenRead = false;
            DoUpload();
         }
      }
      else if (result._isAppend)
      {
         if (result._status != TransferDiskLooper::Result::OKAY)
         {
            String errStr(str(STR_ERROR_WRITING_TO_FILE));
            errStr += _currentFileName;
            ((ShareWindow*)Looper())->LogMessage(LOG_ERROR_MESSAGE, errStr());
            AbortSession(true, true);
            return;
         }
         _currentFileBytesDone += result._numBytes;
         _saveLastFileBytesDone = _currentFileBytesDone;
         _joinedFile = _currentRemoteName;
         _joinedMD5  = _currentFileMD5;
         if (OnceEvery(OPTIONAL_REFRESH_INTERVAL, _lastRefreshTime)) ((ShareWindow*)Looper())->RefreshTransferItem(this);
         AppendNextPart();
         return;
      }
      else
      {
         _pendingWrites--;
         switch(result._status)
         {
            case TransferDiskLooper::Result::OKAY:
            {
               _transferStamps.AddTail(TransferStamp(system_time(), result._numBytes));
               if (_transferStamps.GetNumItems() > MAX_TRANSFER_STAMP_QUEUE_SIZE) _transferStamps.RemoveHead();

               if (_helperOf)
               {
                  // so that he can show how fast all of us are
                  _helperOf->_transferStamps.AddTail(_transferStamps.Tail());
                  if (_helperOf->_transferStamps.GetNumItems() > MAX_TRANSFER_STAMP_QUEUE_SIZE) _helperOf->_transferStamps.RemoveHead();
               }

               _autoRestart = (_isHelper == false);  // mark to restart on error only if we got something (to avoid endless cycling)
               _currentFileBytesDone += result._numBytes;
               _saveLastFileBytesDone = _currentFileBytesDone;
               ((ShareWindow*)Looper())->AddToTransferCounts(false, (uint32) result._numBytes);
               if (_isHelper)
               {
                  if ((_currentFileBytesDone >= _currentFileSize)&&(_helperOf)) BMessenger(_helperOf).SendMessage(TRANSFER_COMMAND_CHECK_HELPERS);
               }
               else if (_currentFileBytesDone < _currentFileSize)
               {
                  CheckHelpers();
                  if (_joining) return;
               }
               else
               {
                  StopHelpers();   // we were faster
                  if (HasJoined())
                  {
                     JoinSegments();   // nothing to join, but the file has to be verified
                     return;
                  }
                  FinishDownloadFile();
               }
               if (OnceEvery(OPTIONAL_REFRESH_INTERVAL, _lastRefreshTime)) ((ShareWindow*)Looper())->RefreshTransferItem(this);
            }
            break;

            case TransferDiskLooper::Result::BAD_CHECKSUM:
            {
               String errStr("Data Checksum mismatch in file [");
               errStr += _currentFileName;

               char temp[256];
               sprintf(temp, "] (mine=%lu, his=%lu, %lu bytes)", (unsigned long) result._myChecksum, (unsigned long) result._hisChecksum, (unsigned long) result._numBytes);
               errStr += temp;

               errStr += " This shouldn't ever happen... looks like something is garbling your incoming TCP stream!?!?";

               ((ShareWindow*)Looper())->LogMessage(LOG_ERROR_MESSAGE, errStr());
               AbortSession(true);
            }
            return;

            case TransferDiskLooper::Result::UNKNOWN_FORMAT:
               ((ShareWindow*)Looper())->LogMessage(LOG_ERROR_MESSAGE, str(STR_ERROR_UNKNOWN_DATA_FORMAT));
               AbortSession(true);
            return;

            default:
            {
               String errStr(str(STR_ERROR_WRITING_TO_FILE));
               errStr += _currentFileName;
               ((ShareWindow*)Looper())->LogMessage(LOG_ERROR_MESSAGE, errStr());
               AbortSession(true, true);  // most likely the disk is full:  don't try again at once
            }
            return;
         }
      }
   }

   BMessage signal(MUSCLE_THREAD_SIGNAL);   // there may be events that had to wait for us
   MessageReceived(&signal);
}

void ShareFileTransfer :: SharesScanComplete()
{
   MessageRef temp = _saveFileListMessage;    // save this separately
   _saveFileListMessage.Reset();   // clear this first, just to avoid any potential re-entrancy problems

   const Message * msg = temp();
   if (msg)
   {
      MD5Looper * md5Looper = new MD5ReceiveLooper();
      const char * nextFile;
      for (int i=0; (msg->FindString("files", i, &nextFile) == B_NO_ERROR); i++) 
      {
         String nextPath;
         if (msg->FindString("beshare:Path", i, nextPath) == B_NO_ERROR) CheckPath(nextPath);
         md5Looper->AddEntryRef(((ShareWindow*)Looper())->FindSharedFile(nextFile), nextPath());
      }

      if (md5Looper->StartProcessing(TRANSFER_COMMAND_MD5_RECV_READ_DONE, temp, BMessenger(this), &_shutdownFlag) == B_NO_ERROR) 
      {
         SendNotifyQueuedMessage();  // so they know they are waiting for us to get done...
         _md5Loopers.Put(md5Looper, true);
         ResetTransferTime();  // don't kill us due to inactivity while we're checksumming!
         ((ShareWindow*)Looper())->RefreshTransferItem(this);
      }
      else 
      {
         delete md5Looper;
         AbortSession(true);
      }
   }
}

String
ShareFileTransfer ::
GetPartialFileKey(const String & path, const String & partialName) const
{
   BEntry entry;
   BPath dirPath;
   if ((_dir.GetEntry(&entry) == B_NO_ERROR)&&(entry.GetPath(&dirPath) == B_NO_ERROR)) return String(dirPath.Path())+"/"+path+"/"+partialName;
   return path+"/"+partialName;
}


// Makes (partialName) the unfinished file of (fileName), unless another download is using it.
status_t
ShareFileTransfer ::
ClaimPartialFile(const String & fileName, const String & path, const String & partialName)
{
   const String key = GetPartialFileKey(path, partialName);
   const String * oldKey = _partialFileClaims.Get(fileName);
   if ((oldKey == NULL)||(*oldKey != key))
   {
      if (_claimedPartialFiles.ContainsKey(key)) return B_BUSY;
      ReleasePartialFile(fileName);
      _claimedPartialFiles.Put(key, true);
      _partialFileClaims.Put(fileName, key);
   }
   _partialNames.Put(fileName, partialName);
   return B_NO_ERROR;
}


// Chooses the unfinished file of every file we are about to ask for.
void
ShareFileTransfer ::
ClaimPartialFiles()
{
   HashtableIterator<String, OffsetAndPath> iter = _fileSet.GetIterator();
   const String * nextKey;
   const OffsetAndPath * nextValue;
   while((nextKey = iter.GetNextKey())&&(nextValue = iter.GetNextValue()))
   {
      String path(nextValue->_path);
      CheckPath(path);

      String partialName;
      if (_partialNames.Get(*nextKey, partialName) != B_NO_ERROR) partialName = PartialFileName(*nextKey);

      String name(*nextKey);
      while(ClaimPartialFile(*nextKey, path, partialName) != B_NO_ERROR)
      {
         name = NextFileName(name);
         partialName = PartialFileName(name);
      }
   }
}


void
ShareFileTransfer ::
ReleasePartialFile(const String & fileName)
{
   String key;
   if (_partialFileClaims.Remove(fileName, key) == B_NO_ERROR) (void) _claimedPartialFiles.Remove(key);
}


void
ShareFileTransfer ::
ReleasePartialFiles()
{
   HashtableIterator<String, String> iter = _partialFileClaims.GetIterator();
   const String * nextKey;
   while((nextKey = iter.GetNextValue()) != NULL) (void) _claimedPartialFiles.Remove(*nextKey);
   _partialFileClaims.Clear();
}


bool
ShareFileTransfer ::
HasRoomFor(const BDirectory & dir, off_t numBytes) const
{
   node_ref dirNode;
   if ((numBytes <= 0)||(dir.GetNodeRef(&dirNode) != B_NO_ERROR)) return true;

   BVolume volume(dirNode.device);
   if ((volume.InitCheck() != B_NO_ERROR)||(volume.Capacity() <= 0)) return true;  // we can't tell, so just try
   return (volume.FreeBytes() >= numBytes);
}


// Opens the file that the data of (_currentRemoteName) goes to, from (startByte) on.
status_t
ShareFileTransfer ::
OpenDownloadFile(const BDirectory & dir, const String & path, off_t startByte)
{
   String partialName;
   if (_partialNames.Get(_currentRemoteName, partialName) != B_NO_ERROR) partialName = PartialFileName(_currentRemoteName);

   _currentFile.Unset();
   _currentFileIsPartial = true;

   BEntry entry(&dir, partialName());
   if (startByte > 0)
   {
      // Double check:  The sender starts where the file ended that we told him about.  Is it still
      // like that?  If not, the bytes in between would be missing.
      off_t size;
      if (entry.Exists())
      {
         if ((entry.GetSize(&size) != B_NO_ERROR)||(size != startByte)) size = -1;
      }
      else
      {
         // It was the file with the real name.  If that one isn't complete, mark it as unfinished
         // now.  A symlink (apparently some people want this? ;^)) stays as it is.
         BEntry realEntry(&dir, _currentRemoteName());
         BEntry target(&dir, _currentRemoteName(), true);
         if ((target.GetSize(&size) != B_NO_ERROR)||(size != startByte)) size = -1;
         else if ((startByte >= _currentFileSize)||(realEntry.IsSymLink()))
         {
            entry = target;
            _currentFileIsPartial = false;
         }
         else
         {
            const status_t ret = realEntry.Rename(partialName());
            if (ret != B_NO_ERROR) return ret;
            entry = realEntry;
         }
      }
      if (size < 0)
      {
         String errStr(str(STR_UNFINISHED_FILE_CHANGED));
         errStr += _currentFileName;
         ((ShareWindow*)Looper())->LogMessage(LOG_ERROR_MESSAGE, errStr());
         return B_MISMATCHED_VALUES;
      }
   }
   else
   {
      // We start from the beginning, so an unfinished file with this name is of some other
      // file.  Leave it alone, and use another name.
      String name(_currentRemoteName);
      off_t size;
      while(((entry.Exists())&&((entry.GetSize(&size) != B_NO_ERROR)||(size > 0)))||(ClaimPartialFile(_currentRemoteName, path, partialName) != B_NO_ERROR))
      {
         name = NextFileName(name);
         partialName = PartialFileName(name);
         const status_t ret = entry.SetTo(&dir, partialName());
         if (ret != B_NO_ERROR) return ret;
      }
   }

   status_t ret = _currentFile.SetTo(&entry, B_WRITE_ONLY|((startByte > 0)?B_OPEN_AT_END:(B_CREATE_FILE|B_ERASE_FILE)));
   if (ret == B_NO_ERROR) ret = entry.GetRef(&_currentFileEntry);
   return ret;
}


// The current file has arrived completely:  Give it its real name.
void
ShareFileTransfer ::
FinishDownloadFile()
{
   (void) _origFileSet.Remove(_currentRemoteName);  // so we won't try to get it again on restart...
   if (_currentFileIsPartial == false) return;
   _currentFileIsPartial = false;

   BEntry entry(&_currentFileEntry);
   String name(_currentRemoteName);
   status_t ret;
   while((ret = entry.Rename(name())) == B_FILE_EXISTS) name = NextFileName(name);

   if (ret == B_NO_ERROR)
   {
      _currentFileName = name;
      (void) entry.GetRef(&_currentFileEntry);
      (void) _partialNames.Remove(_currentRemoteName);
   }
   else
   {
      String errStr(str(STR_ERROR_WRITING_TO_FILE));
      errStr += _currentFileName;
      ((ShareWindow*)Looper())->LogMessage(LOG_ERROR_MESSAGE, errStr());
   }
   ReleasePartialFile(_currentRemoteName);
}


void
ShareFileTransfer::
AbortSession(bool error, bool forceNoRestart, bool notifyWindow)
{
   if ((error == false)||(forceNoRestart)) _autoRestart = false;  // don't restart if we are done or the user asked to be stopped...
   _isConnecting = _isAccepting = _isConnected = _isWaitingOnLocal = _isWaitingOnRemote = false;
   CancelDiskAccess();
   _currentFile.Unset();
   if (_isHelper)
   {
      if (_isFinished) return;   // we are about to be removed
      notifyWindow = false;
      if (_helperOf) _helperOf->HelperGone(this);
      _helperOf = NULL;

      // Our caller may still need us, or be ourselves
      BMessage removeMsg(ShareWindow::SHAREWINDOW_COMMAND_REMOVE_SESSION);
      removeMsg.AddPointer("who", this);
      Looper()->PostMessage(&removeMsg);
   }
   _currentFileBytesDone = _currentFileSize = -1;
   _errorOccurred = error;
   const bool hasSession = ((_mtt)||(_joining));
   if (_restartingForSegments == false)
   {
      StopHelpers();
      ReleasePartialFiles();
      _joining = false;
   }
   _isFinished = true;

   if ((hasSession)&&(notifyWindow)) ((ShareWindow*)Looper())->FileTransferDisconnected(this);
   if (_mtt)
   {
      _mtt->ShutdownInternalThread();
      delete _mtt;
      _mtt = NULL;
   }
   ResetTransferTime();

   if (_autoRestart)
   {
      _autoRestart = false;
      RestartSession();
      ((ShareWindow*)Looper())->DequeueTransferSessions();   
   }
}


status_t
ShareFileTransfer ::
StartFileMD5(const entry_ref & file, const String & fileName)
{
   MD5Looper * looper = new FileMD5Looper(file);
   const status_t ret = looper->StartProcessing(TRANSFER_COMMAND_FILE_MD5_DONE, MessageRef(), BMessenger(this), &_shutdownFlag);
   if (ret == B_NO_ERROR) _fileMD5Loopers.Put(looper, fileName);
                     else delete looper;
   return ret;
}


void
ShareFileTransfer ::
DownloadsFinished()
{
   ((ShareWindow*)Looper())->DoBeep(SYSTEM_SOUND_DOWNLOAD_FINISHED);
   String detail = (_currentFileName.Length() > 0) ? _currentFileName : String("File transfer");
   if (_remoteUserName.Length() > 0) { detail += " ("; detail += _remoteUserName; detail += ")"; }
   ShowNotification(str(STR_NOTIFY_DOWNLOADS), str(STR_NOTIFY_DOWNLOAD_COMPLETE), detail.Cstr());
}


void
ShareFileTransfer ::
SetHelperCandidates(const char * fileName, const Queue<String> & userKeys)
{
   _helperCandidates.Put(fileName, userKeys);

   // We can only trust the helpers if we know the MD5 of the file that we want to have
   OffsetAndPath * oap = _origFileSet.Get(fileName);
   if (oap) oap->_wantMD5 = true;
   oap = _fileSet.Get(fileName);
   if (oap) oap->_wantMD5 = true;
}


void
ShareFileTransfer ::
SetHelperOf(ShareFileTransfer * forWhom, const char * fileName, const char * path, off_t start, off_t length)
{
   _isHelper      = true;
   _helperOf      = forWhom;
   _segmentStart  = start;
   _segmentLength = length;
   _limitDivisor  = forWhom->_limitDivisor;

   AddRequestedFileName(fileName, start, path, NULL, length);
   OffsetAndPath * oap = _origFileSet.Get(fileName);
   if (oap) oap->_unchecked = oap->_wantMD5 = true;
   _fileSet = _origFileSet;
}


off_t
ShareFileTransfer :: Segment ::
GetSize() const
{
   off_t size;
   return ((_hasFile)&&(BEntry(&_file).GetSize(&size) == B_NO_ERROR)) ? muscleMin(size, _length) : 0;
}


int32
ShareFileTransfer ::
GetSegmentOf(const ShareFileTransfer * helper) const
{
   for (uint32 i=0; i<_segments.GetNumItems(); i++) if (_segments[i]._helper == helper) return i;
   return -1;
}


// Returns true iff we know that the segment is from the file that we want to have.
bool
ShareFileTransfer ::
IsUsable(const Segment & segment) const
{
   return ((_currentFileMD5.HasChars())&&(segment._md5 == _currentFileMD5));
}


bool
ShareFileTransfer ::
IsComplete(const Segment & segment) const
{
   return ((segment._helper) ? (segment._helper->_currentFileBytesDone >= segment._length) : (segment.GetSize() >= segment._length));
}


// Returns how much of the file has arrived, in addition to what we have downloaded ourselves
off_t
ShareFileTransfer ::
GetBytesFromHelpers() const
{
   off_t ret = 0;
   for (uint32 i=0; i<_segments.GetNumItems(); i++)
   {
      const Segment & s = _segments[i];
      const off_t size = (s._helper) ? muscleMax((off_t)0, s._helper->_currentFileBytesDone) : s.GetSize();
      const off_t end  = s._start+size;
      ret += muscleMax((off_t)0, end-muscleMax(s._start, _currentFileBytesDone));
   }
   return ret;
}


// Our average speed since the current file was started.  At least 1.
off_t
ShareFileTransfer ::
GetBytesPerSecond() const
{
   const bigtime_t elapsed = system_time()-_rateSince;
   if ((_rateSince == 0)||(elapsed <= 0)||(_currentFileBytesDone <= _rateOffset)) return 1;
   return muscleMax((off_t)1, (off_t)(((_currentFileBytesDone-_rateOffset)*1000000.0)/elapsed));
}


// Called by our helpers when they stop, whatever the reason
void
ShareFileTransfer ::
HelperGone(ShareFileTransfer * helper)
{
   const int32 index = GetSegmentOf(helper);
   if (index < 0) return;

   Segment & s = _segments[index];
   s._helper = NULL;
   if (s.GetSize() < s._length)
   {
      // He has left, or doesn't let us in, or has another file.  We won't ask him again.
      Queue<String> * candidates = _helperCandidates.Get(_currentRemoteName);
      if (candidates) (void) candidates->RemoveAllInstancesOf(s._userKey);
   }
   UpdateLimits();
   BMessenger(this).SendMessage(TRANSFER_COMMAND_CHECK_HELPERS);
}


void
ShareFileTransfer ::
UpdateLimits()
{
   uint32 numSessions = 1;
   for (uint32 i=0; i<_segments.GetNumItems(); i++) if (_segments[i]._helper) numSessions++;
   SetLimitDivisor(numSessions);
   for (uint32 j=0; j<_segments.GetNumItems(); j++) if (_segments[j]._helper) _segments[j]._helper->SetLimitDivisor(numSessions);
}


void
ShareFileTransfer ::
DropSegment(uint32 index)
{
   Segment s = _segments[index];
   (void) _segments.RemoveItemAt(index);
   if (s._helper)
   {
      s._helper->_helperOf = NULL;   // he doesn't have to tell us
      s._helper->AbortSession(false, true);
   }
   if (s._hasFile) (void) BEntry(&s._file).Remove();
   if (s._claim.HasChars()) (void) _claimedPartialFiles.Remove(s._claim);
}


void
ShareFileTransfer ::
StopHelpers()
{
   while(_segments.HasItems()) DropSegment(_segments.GetNumItems()-1);
   if (_limitDivisor != 1) UpdateLimits();
}


// Looks if there is something to do about our helpers.  Called whenever there is progress.
void
ShareFileTransfer ::
CheckHelpers()
{
   if ((_uploadSession)||(_isHelper)||(_joining)||(_isConnected == false)||(_currentFileBytesDone < 0)||(_currentFileBytesDone >= _currentFileSize)) return;

   // Forget those who have another file
   if (_currentFileMD5.HasChars())
   {
      for (int32 i=((int32)_segments.GetNumItems())-1; i>=0; i--)
      {
         if ((_segments[i]._md5.IsEmpty())||(_segments[i]._md5 == _currentFileMD5)) continue;

         Queue<String> * candidates = _helperCandidates.Get(_currentRemoteName);
         if (candidates) (void) candidates->RemoveAllInstancesOf(_segments[i]._userKey);

         // There must not be a gap, so those that come before it have to go too
         while(i >= 0) DropSegment(i--);
         UpdateLimits();
      }
   }

   while((_segments.HasItems())&&(_currentFileBytesDone >= _segments.Head()._start))
   {
      const Segment & s = _segments.Head();
      const off_t end = s._start+s._length;
      if (_currentFileBytesDone < end)
      {
         if (IsUsable(s))
         {
            if (IsComplete(s))
            {
               JoinSegments();
               return;
            }

            // He isn't done yet.  If he will be done before us, then we wait for him.  We go on in the meantime,
            // in case something goes wrong.  Otherwise take what he has, if that is worth a new connection.
            const off_t arrived = s._helper ? s._helper->_currentFileBytesDone : s.GetSize();
            const off_t ourRate = GetBytesPerSecond();
            if ((s._helper)&&(((double)(s._length-arrived))/s._helper->GetBytesPerSecond() < ((double)(end-_currentFileBytesDone))/ourRate)) return;
            if ((s._start+arrived-_currentFileBytesDone)/ourRate >= MIN_HELP_SECONDS)
            {
               JoinSegments();
               return;
            }
         }
         else if ((_currentFileMD5.IsEmpty())||((s._helper)&&(s._helper->_isConnected))) return;  // we will know more later
      }
      DropSegment(0);
      UpdateLimits();
   }

   StartHelpers();
}


void
ShareFileTransfer ::
StartHelpers()
{
   const Queue<String> * candidates = _helperCandidates.Get(_currentRemoteName);
   const off_t rate = GetBytesPerSecond();
   if ((candidates == NULL)||(candidates->IsEmpty())||(_segments.GetNumItems() >= 32)||(system_time()-_rateSince < 2000000)||(rate <= 1)) return;

   Queue<String> idle;
   uint32 numHelpers = 0;
   for (uint32 i=0; i<candidates->GetNumItems(); i++)
   {
      bool busy = false;
      for (uint32 j=0; j<_segments.GetNumItems(); j++) if ((_segments[j]._helper)&&(_segments[j]._userKey == (*candidates)[i])) busy = true;
      if (busy) numHelpers++;
           else (void) idle.AddTail((*candidates)[i]);
   }

   bool started = false;
   while((idle.HasItems())&&(numHelpers < MAX_HELPERS))
   {
      // Everybody who is going to share the rest with us gets the same part of it
      const off_t gapEnd = _segments.HasItems() ? _segments.Head()._start : _currentFileSize;
      const off_t gap    = gapEnd-_currentFileBytesDone;
      const off_t length = gap/(1+muscleMin(idle.GetNumItems(), (uint32)(MAX_HELPERS-numHelpers)));
      if ((length < MIN_SEGMENT_SIZE)||(gap/rate < MIN_HELP_SECONDS)) break;

      Segment s;
      s._start  = gapEnd-length;
      s._length = length;
      (void) idle.RemoveHead(s._userKey);

      const OffsetAndPath * oap = _origFileSet.Get(_currentRemoteName);
      s._helper = oap ? ((ShareWindow*)Looper())->StartHelper(this, s._userKey, _dir, _currentRemoteName(), oap->_path(), s._start, s._length) : NULL;
      if (s._helper == NULL) continue;

      (void) _segments.AddHead(s);
      numHelpers++;
      started = true;
   }
   if (started) UpdateLimits();
}


// Leaves the sender alone and appends what our helpers have.
void
ShareFileTransfer ::
JoinSegments()
{
   _joining = true;
   CancelDiskAccess();
   if (_mtt)
   {
      _mtt->ShutdownInternalThread();
      delete _mtt;
      _mtt = NULL;
   }
   _isConnected = _isConnecting = _isWaitingOnRemote = false;
   ResetTransferTime();

   // There may be more in the file than we were told
   if (_currentFile.GetSize(&_currentFileBytesDone) != B_NO_ERROR)
   {
      AbortSession(true, true);
      return;
   }

   // This one is wanted in any case
   if ((_segments.HasItems())&&(_segments.Head()._helper)) _segments.Head()._helper->AbortSession(false, true);
   ((ShareWindow*)Looper())->RefreshTransferItem(this);
   AppendNextPart();
}


void
ShareFileTransfer ::
AppendNextPart()
{
   while((_segments.HasItems())&&(_segments.Head()._start <= _currentFileBytesDone))
   {
      const Segment & s = _segments.Head();
      if ((s._helper)&&(IsUsable(s))&&(IsComplete(s)))
      {
         s._helper->AbortSession(false, true);   // he is only waiting for the connection to be closed
         continue;
      }

      const off_t offset = _currentFileBytesDone-s._start;
      if (offset < s._length)
      {
         if (s._helper) break;   // still at work

         const off_t numBytes = muscleMin(s.GetSize()-offset, (off_t)APPEND_SIZE);
         if ((numBytes > 0)&&(IsUsable(s)))
         {
            if (GetDiskLooper()->Append(&_currentFile, s._file, offset, numBytes) != B_NO_ERROR) AbortSession(true, true);
            return;   // we will be called again
         }
      }
      DropSegment(0);
   }
   UpdateLimits();

   if (_currentFileBytesDone >= _currentFileSize) VerifyFile();
   else
   {
      _restartingForSegments = true;
      RestartSession();
      _restartingForSegments = _joining = false;
      ((ShareWindow*)Looper())->DequeueTransferSessions();
   }
}


// Everything is there.  Make sure that it is what the sender has.
void
ShareFileTransfer ::
VerifyFile()
{
   StopHelpers();
   _currentFile.Unset();

   // This may have been the sender's
   BNode node(&_currentFileEntry);
   (void) node.RemoveAttr(CACHED_MD5_HASH_NAME);

   _shutdownFlag = false;
   if (StartFileMD5(_currentFileEntry, _currentRemoteName) != B_NO_ERROR) AbortSession(true, true);
}


void
ShareFileTransfer ::
FileVerified(const String & md5)
{
   if ((md5.HasChars())&&(md5 == _joinedMD5))
   {
      _joinedFile.Clear();
      FinishDownloadFile();
      if (_origFileSet.IsEmpty())
      {
         _joining = false;
         _autoRestart = false;
         _errorOccurred = false;
         _isFinished = true;
         _fileSet.Clear();
         ReleasePartialFiles();
         DownloadsFinished();
         ((ShareWindow*)Looper())->FileTransferDisconnected(this);
         return;
      }
   }
   else
   {
      // One of the helpers was wrong about his file.  Start again, without any.
      String errStr(str(STR_PARTS_DONT_FIT));
      errStr += _currentFileName;
      ((ShareWindow*)Looper())->LogMessage(LOG_ERROR_MESSAGE, errStr());
      (void) _helperCandidates.Remove(_currentRemoteName);
      if (_currentFileIsPartial) (void) BEntry(&_currentFileEntry).Remove();
   }
   _joinedFile.Clear();
   RestartSession();
   ((ShareWindow*)Looper())->DequeueTransferSessions();
}


// Creates the file for the part that we were told to download.
status_t
ShareFileTransfer ::
OpenSegmentFile(const BDirectory & dir, const String & path)
{
   const int32 index = _helperOf->GetSegmentOf(this);
   if (index < 0) return B_ERROR;
   Segment & s = _helperOf->_segments[index];

   for (int i=1; i<1000; i++)
   {
      char suffix[32];
      sprintf(suffix, " (%i)", i);
      const String partialName = PartialFileName(_currentRemoteName+suffix);
      const String key = GetPartialFileKey(path, partialName);
      if (_claimedPartialFiles.ContainsKey(key)) continue;

      BEntry entry(&dir, partialName());
      int32 one = 1;
      if ((entry.Exists())&&(BNode(&entry).ReadAttr(SEGMENT_ATTRIBUTE, B_INT32_TYPE, 0, &one, sizeof(one)) != sizeof(one))) continue;

      status_t ret = _currentFile.SetTo(&entry, B_WRITE_ONLY|B_CREATE_FILE|B_ERASE_FILE);
      if (ret == B_NO_ERROR) ret = entry.GetRef(&s._file);
      if (ret != B_NO_ERROR) return ret;

      (void) _currentFile.WriteAttr(SEGMENT_ATTRIBUTE, B_INT32_TYPE, 0, &one, sizeof(one));
      s._hasFile = true;
      s._claim   = key;
      _claimedPartialFiles.Put(key, true);
      return B_NO_ERROR;
   }
   return B_ERROR;
}


void 
ShareFileTransfer ::
Update(BView * lv, const BFont * font)
{
   BListItem::Update(lv, font);

   font_height fontAttrs;
   font->GetHeight(&fontAttrs);
   _fontAscent = fontAttrs.ascent;
   _fontHeight = fontAttrs.descent+_fontAscent;

   float totalHeight = ceil(_fontHeight+1.0f);
   SetHeight(2.0f*totalHeight+max_c(totalHeight,_bitmap?_bitmap->Bounds().Height():0)+4.0f);
}

void ShareFileTransfer :: DrawText(BView * lv, const BRect & r, const BBitmap * b, const char * text, float y, float iconBottom)
{
   lv->DrawString(text, BPoint(r.left+2.0f+(((b)&&((y-_fontAscent)<=iconBottom))?(b->Bounds().Width()+6.0f):2.0f), y+r.top));
}

void 
ShareFileTransfer ::
DrawItem(BView * lv, BRect itemRect, bool /*complete*/)
{
   ShareWindow * win = (ShareWindow *) Looper();
   if ((win == NULL)||(itemRect.Width() <= 0)||(itemRect.Height() <= 0)) return; // dunno why this is necessary, but it is...

   BView * doubleBufferView = win->GetDoubleBufferView();
   if (doubleBufferView == NULL) return;

   BBitmap * doubleBufferBitmap = win->GetDoubleBufferBitmap(itemRect.Width(), itemRect.Height());
   if (doubleBufferBitmap == NULL) return;

   if (doubleBufferBitmap->Lock())
   {
      const uint32 colorType = ((_isWaitingOnLocal)||(_isWaitingOnRemote)||(_isConnected)||(_isConnecting)) ? (_uploadSession ? (_beginTransferEnabled ? COLOR_UPLOAD : COLOR_PAUSEDUPLOAD) : COLOR_DOWNLOAD) : COLOR_BORDERS;
      const int colorDiff = (colorType == COLOR_BORDERS) ? 10 : 20;
      rgb_color backgroundColor = ModifyColor(win->GetColor(colorType), colorDiff);
    
      BRect drawRect(0,0,itemRect.Width(),itemRect.Height());

      BRegion Region;
      Region.Include(drawRect);
      doubleBufferView->ConstrainClippingRegion(&Region);

      BRect colorRect = drawRect;
      colorRect.InsetBy(1.0f, 1.0f);  // avoid flicker by not drawing on the outer layer of pixels 
      String text;
      const off_t currentFileBytesDone = _currentFileBytesDone+GetBytesFromHelpers();
      float percent = (((_isConnected)||(_joining))&&(_currentFileSize > 0)) ? ((float)currentFileBytesDone)/_currentFileSize : ((_saveLastFileSize > 0) ? ((float)_saveLastFileBytesDone)/_saveLastFileSize : 0.0f);
      BRect fillRectRight(colorRect);
      fillRectRight.left = (colorRect.left + colorRect.Width()*percent);
      doubleBufferView->SetHighColor(backgroundColor);
      doubleBufferView->FillRect(fillRectRight);

      rgb_color barColor = backgroundColor;
      BRect fillRectLeft(colorRect);
      {
         barColor = ModifyColor(win->GetColor(colorType), -colorDiff);
         fillRectLeft.right = fillRectRight.left;
         doubleBufferView->SetHighColor(barColor);
         doubleBufferView->FillRect(fillRectLeft);

         // Do little scrolly barber pole animation thingy
         {
            _animShift += 2.0f;
            if (_animShift > ANIM_RECT_SPACING*2.0f) _animShift -= (ANIM_RECT_SPACING*2.0f);

            doubleBufferView->SetHighColor(win->GetColor(colorType));

            BRegion barberRegion;
            barberRegion.Include(fillRectLeft);
            doubleBufferView->ConstrainClippingRegion(&barberRegion);
            for (float rl=fillRectRight.right+(ANIM_RECT_SPACING*4)-_animShift; rl >= -ANIM_RECT_SPACING; rl -= ANIM_RECT_SPACING*2.0f)
            {
               const BPoint points[4] = {
                  BPoint(rl,                   fillRectLeft.top),
                  BPoint(rl-ANIM_RECT_WIDTH,   fillRectLeft.top),
                  BPoint(rl-ANIM_RECT_SPACING*4, fillRectLeft.bottom),
                  BPoint(ANIM_RECT_WIDTH+(rl-ANIM_RECT_SPACING*4), fillRectLeft.bottom)
               };
               doubleBufferView->FillPolygon(points, ARRAYITEMS(points));
            }
            doubleBufferView->ConstrainClippingRegion(&Region);
         }
      }

      bool addSizeData = true;
      if (_errorOccurred) 
      {
         if (_banEndTime > 0)
         {
            text = str(STR_BANNED);
            if (_banEndTime != BESHARE_UNKNOWN_BAN_TIME_LEFT)
            {
               text += ' ';
               if (_banEndTime == ((uint64)-1)) text += str(STR_FOREVER);
               else
               {
                  text += str(STR_UNTIL);
                  time_t tt = _banEndTime/1000000;
                  struct tm * t = localtime(&tt);
                  if (t)
                  {
                     struct tm then = *t;
                     tt = GetCurrentTime64()/1000000;
                     t = localtime(&tt);
                     if (t) 
                     {
                        char buf[128];

                        // Only show the date if it's different from today's date
                        struct tm now = *t;
                        if ((now.tm_year != then.tm_year)||
                            (now.tm_yday != then.tm_yday))
                        {
                           sprintf(buf, " %i/%i/%02i", then.tm_mon+1, then.tm_mday, then.tm_year%100); 
                           text += buf;
                        }
    
                        sprintf(buf, " %02i:%02i", then.tm_hour, then.tm_min);
                        text += buf;
                     }
                  }
               }
            }
         }
         else text = str(STR_AN_ERROR_OCCURRED);
      }
      else
      {
              if (_isWaitingOnLocal) text = str(STR_QUEUED_LOCAL_MACHINE_TOO_BUSY);
         else if (_isWaitingOnRemote) text = str(STR_QUEUED_REMOTE_MACHINE_TOO_BUSY);
         else if (_joining) text = str(STR_JOINING_PARTS);
         else if (_isConnected)
         {
            if (_md5Loopers.GetNumItems() > 0) text = str(STR_EXAMINING_FILES);
            else
            {
               text = _uploadSession ? str(STR_SENT) : str(STR_RCVD);

               bool useCurrent = (_currentFileSize > 0); 
               text += GetFileSizeDataString(useCurrent ? currentFileBytesDone : _saveLastFileBytesDone, useCurrent ? _currentFileSize : _saveLastFileSize);
               addSizeData = false;

               if (_transferStamps.GetNumItems() > 2)
               {
                  bigtime_t elapsedTime = system_time() - _transferStamps.Head().GetWhen();
                  if (elapsedTime > 0)
                  {
                     uint64 bytesInQueue = 0;
                     for (int32 i=_transferStamps.GetNumItems()-1; i>=0; i--) bytesInQueue += _transferStamps[i].GetNumBytes();

                     // Add performance info, e.g. (45%, 43KB/sec, 5:05)
                     String perf;

                     // Numeric percentage complete, alongside the progress bar.
                     if ((_currentFileSize > 0)&&(percent >= 0.0f))
                     {
                        char pbuf[12];
                        sprintf(pbuf, "%d%%, ", (int)(percent*100.0f + 0.5f));
                        perf += pbuf;
                     }

                     uint64 bytesPerSecond = (((bytesInQueue)*1000000LL)/elapsedTime);
                     uint64 bytesToGo      = _currentFileSize-currentFileBytesDone;
                     uint64 secondsToGo    = (bytesPerSecond > 0) ? (bytesToGo/bytesPerSecond) : 0;

                     char buf[32];
                     GetByteSizeString(bytesPerSecond, buf); 
                     perf += buf;
                     perf += str(STR_SEC);
                 
                     if (secondsToGo >= (60*60)) sprintf(buf, "%Lu:%02Lu:%02Lu", (unsigned long long) secondsToGo/(60*60), (unsigned long long) (secondsToGo/60)%60, (unsigned long long) secondsToGo%60);
                                            else sprintf(buf, "%Lu:%02Lu", (unsigned long long) secondsToGo/60, (unsigned long long) secondsToGo%60);
                     perf += buf;
                     
                     String full = text;
                     full += " (";
                     full += perf;
                     full += ")";

                     // In a narrow pane, how far and how fast matters more than the sizes
                     const float textWidth = colorRect.Width()-6.0f;
                     text = (doubleBufferView->StringWidth(full()) <= textWidth) ? full : perf;
                  }
               }
            }
         }
         else
         {
                 if (_isAccepting) text = str(STR_AWAITING_CALLBACK);
            else if (_isConnecting) text = str(STR_CONNECTING);
            else if (_isFinished) 
            {
               if (_wasConnected) text = (_fileSet.GetNumItems() == 0) ? str(STR_DOWNLOAD_COMPLETE) : str(STR_DOWNLOAD_ABORTED);
                             else text = str(STR_COULDNT_CONNECT);
            }
            else text = _uploadSession ? str(STR_PREPARING_TO_UPLOAD) : str(STR_PREPARING_TO_DOWNLOAD);
         }
      }

      if (addSizeData) 
      {
         String fsds = GetFileSizeDataString(_saveLastFileBytesDone, _saveLastFileSize);
         if (fsds.Length() > 0) 
         {
            text += " - ";
            text += fsds;
         }
      }

      char line2[64];
      sprintf(line2, "(%i/%i) %s ", _currentFileIndex, _origFileSetSize, _uploadSession?str(STR_TO):str(STR_FROM));
      String line2Str(_isHelper ? str(STR_PART_OF_THE_FILE_FROM) : line2);
      line2Str += _displayRemoteUserName;
      line2Str += " (";
      line2Str += _remoteSessionID;
      line2Str += ")";
      if ((_security())&&(_security()->Get() == TransferSecurityState::ENCRYPTED))
      {
         line2Str += ", ";
         line2Str += str(STR_ENCRYPTED);
      }

      const char * cfn = _currentFileName();
      if (cfn[0] == '\0')
      {
         // Get the first name from the set then, if possible
         const String * first = _fileSet.GetIterator().GetNextKey();
         if (first) cfn = first->Cstr();
      }
      if (cfn[0] == '\0')
      {
         // Still nothing?  Get the first name from the orig set then, if possible
         const String * first = _origFileSet.GetIterator().GetNextKey();
         if (first) cfn = first->Cstr();
      }

      float vNudge = 2.0f;
      float vSpace = (colorRect.Height()-(_fontHeight*3.0f))/4.0f;
      float topTextY = vSpace+_fontHeight-vNudge;
      float iconHeight = _bitmap?_bitmap->Bounds().Height():0.0f;
      float iconBottom = (topTextY-(_fontHeight/2.0f))+(iconHeight/2.0f);
      if (iconBottom < iconHeight) iconBottom = iconHeight;

      // Themed text colour: the row backgrounds are subtle tints of the theme
      // background, so the palette's text colour contrasts in light & dark mode.
      doubleBufferView->SetHighColor(win->GetColor(COLOR_TEXT));
      for (int i=0; i<2; i++)
      {
         doubleBufferView->SetLowColor((i==0)?barColor:backgroundColor);
         BRegion region((i==0)?fillRectLeft:fillRectRight);
         doubleBufferView->ConstrainClippingRegion(&region);
         DrawText(doubleBufferView, colorRect, _bitmap, cfn, topTextY, iconBottom);
         DrawText(doubleBufferView, colorRect, _bitmap, line2Str(), (colorRect.Height()+_fontHeight-vNudge)/2.0f, iconBottom);
         DrawText(doubleBufferView, colorRect, _bitmap, text(), colorRect.Height()-(vSpace+vNudge), iconBottom);
         doubleBufferView->ConstrainClippingRegion(NULL);
      }

      if (_bitmap)
      {
         doubleBufferView->SetDrawingMode(B_OP_OVER);
         doubleBufferView->DrawBitmap(_bitmap, BPoint(colorRect.left + 2.0f, colorRect.top+iconBottom-_bitmap->Bounds().Height()));
      }

      // Do border highlighting
      bool selected = IsSelected();
      // Bevel derived from the row colour so it works on light and dark themes:
      // raised when unselected, pressed when selected.  B_LIGHTEN_MAX_TINT
      // bleaches any colour to pure white — a white line on dark rows — so
      // lighten only moderately when the row background is dark.
      const bool darkRow = (0.299f*backgroundColor.red + 0.587f*backgroundColor.green + 0.114f*backgroundColor.blue) < 128.0f;
      const rgb_color bevelLight = tint_color(backgroundColor, darkRow ? B_LIGHTEN_1_TINT : B_LIGHTEN_MAX_TINT);
      const rgb_color bevelDark  = tint_color(backgroundColor, B_DARKEN_3_TINT);
      doubleBufferView->SetHighColor(selected ? bevelDark : bevelLight);
      doubleBufferView->StrokeLine(BPoint(drawRect.left, drawRect.top), BPoint(drawRect.right, drawRect.top));
      doubleBufferView->StrokeLine(BPoint(drawRect.left, drawRect.top), BPoint(drawRect.left, drawRect.bottom));
      doubleBufferView->SetHighColor(selected ? bevelLight : bevelDark);
      doubleBufferView->StrokeLine(BPoint(drawRect.left, drawRect.bottom), BPoint(drawRect.right, drawRect.bottom));
      doubleBufferView->StrokeLine(BPoint(drawRect.right, drawRect.top), BPoint(drawRect.right, drawRect.bottom));

      doubleBufferView->ConstrainClippingRegion(NULL);

      doubleBufferView->Sync();
      doubleBufferBitmap->Unlock(); 

      lv->DrawBitmap(doubleBufferBitmap, drawRect, itemRect);
   }
}

String ShareFileTransfer :: GetFileSizeDataString(int64 bd, int64 fs) const
{
   if (fs > 0)
   {
      char doneBuf[32], sizeBuf[32];
      GetByteSizeString(bd, doneBuf);
      GetByteSizeString(fs, sizeBuf);
      char buf[80];
      sprintf(buf, "%s/%s", doneBuf, sizeBuf);
      return buf;
   }
   return "";
}


void
ShareFileTransfer ::
BeginTransfer()
{
   if ((_beginTransferEnabled)&&(_isWaitingOnLocal))
   {
      bool startConnect = false;

      _isWaitingOnLocal = false;
      if (_uploadSession)
      {
         if (_isConnected) 
         {
            if (_fileSet.GetNumItems() > 0) DoUpload();
         }
         else startConnect = true;
      }
      else
      {
         if (_isAccepting)
         {
            uint16 port = _mtt ? _acceptingOn : 0;
            if (port > 0) ((ShareWindow*)Looper())->SendConnectBackRequestMessage(_conn, _remoteSessionID(), port);
                     else ((ShareWindow*)Looper())->LogMessage(LOG_ERROR_MESSAGE, str(STR_ERROR_STARTING_DOWNLOAD_NO_ACCEPT_PORT));
         }
         else startConnect = true;
      }

      if (startConnect)
      {
         if (_mtt)
         {
            if ((_mtt->StartInternalThread() == B_NO_ERROR)&&(_mtt->AddNewConnectSession(_remoteHostName(), _remotePort, GetTransferSessionRef()) == B_NO_ERROR)) _isConnecting = true;
            else ((ShareWindow*)Looper())->LogMessage(LOG_ERROR_MESSAGE, str(STR_ERROR_STARTING_DELAYED_CONNECT));
         }
         else ((ShareWindow*)Looper())->LogMessage(LOG_ERROR_MESSAGE, str(STR_ERROR_STARTING_DELAYED_CONNECT_NO_TRANSCEIVER_THREAD));
      }

      ((ShareWindow *)Looper())->RefreshTransferItem(this);
   }
   UpdateTransferTime();
}


void
ShareFileTransfer ::
OpenCurrentFileFolder()
{
    node_ref tempRef;
    tempRef.device = _currentFileEntry.device;
    tempRef.node = _currentFileEntry.directory;
    BDirectory dir(&tempRef);
    ((ShareWindow*)Looper())->OpenTrackerFolder(dir);
}

status_t
ShareFileTransfer ::
LaunchCurrentItem()
{
   const char * cfn = _currentFileName();
   if (cfn[0] != '\0') return be_roster->Launch(&_currentFileEntry);

   // No current file name?  Get the first name from the set then, if possible
   {
      const String * first = _fileSet.GetIterator().GetNextKey();
      if (first) 
      {
         entry_ref er = ((ShareWindow*)Looper())->FindSharedFile(first->Cstr());
         return be_roster->Launch(&er);
      }
   }

   // Still nothing?  Get the first name from the orig set then, if possible
   {
      const String * first = _origFileSet.GetIterator().GetNextKey();
      if (first) 
      {
         entry_ref er = ((ShareWindow*)Looper())->FindSharedFile(first->Cstr());
         return be_roster->Launch(&er);
      }
   }

   return B_ERROR;
}

void
ShareFileTransfer ::
UpdateTransferTime()
{
   _lastTransferTime = ((_isWaitingOnLocal)||(_isWaitingOnRemote)) ? 0LL : system_time();
}

void
ShareFileTransfer ::
ResetTransferTime()
{
   _lastTransferTime = 0LL;
}


void
ShareFileTransfer ::
RestartSession()
{
   if (_isHelper) return;

   // Close any current session....
   AbortSession(false, true, false);

   // but it isn't over yet!
   _isFinished = false;
   _isWaitingOnLocal = true;
   _currentFileIndex = 0;
   _shutdownFlag = false;  // so our MD5's will work
   
   // Reset our state to the initial state
   _transferStamps.Clear();
   _currentFileName = "";    // gotta reset this!
   _currentRemoteName = "";
   _fileSet = _origFileSet;  // store this in case we need to restart
   _origFileSetSize = _fileSet.GetNumItems();
   _fileSetIter = _fileSet.GetIterator();  // rewind file set
   if (_remoteHostName.Length() > 0) InitConnectSession(_remoteHostName(), _remotePort, _remoteIP, _remoteSessionID());
                                else InitAcceptSession(_remoteSessionID());
}

void
ShareFileTransfer ::
RequeueTransfer()
{
   _isWaitingOnLocal = true;
   SendNotifyQueuedMessage();
}

void 
ShareFileTransfer :: TransferCallbackRejected(uint64 banTimeLeft)
{
   _banEndTime = (banTimeLeft >= BESHARE_UNKNOWN_BAN_TIME_LEFT) ? banTimeLeft : GetCurrentTime64()+banTimeLeft;
   AbortSession(true, true);
}

uint64 
ShareFileTransfer :: GetNumBytesLeftToUpload(const ShareNetClient * snc) const
{
   off_t count = 0;
   if (IsUploadSession())
   {
      if (_currentFileBytesDone < _currentFileSize) count += (_currentFileSize - _currentFileBytesDone);

      HashtableIterator<String, OffsetAndPath> iter = _fileSetIter;  // keeps track of where we are in our fileset for uploading
      const String * nextName;
      while((nextName = iter.GetNextKey()) != NULL) 
      {
         off_t fs = snc->GetSharedFileSize(*nextName);
         if (fs > 0) count += fs;
      }
   }
   return count;
}

};  // end namespace beshare
