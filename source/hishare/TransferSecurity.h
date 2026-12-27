#ifndef TransferSecurity_h
#define TransferSecurity_h

#include "system/MessageTransceiverThread.h"
#include "util/RefCount.h"
#include "util/String.h"

namespace beshare {

/* Encryption of the file transfers (TLS).
 *
 * Every user has a key of his own, that is made when HiShare is started for the first time.
 * Its fingerprint is published on the server, next to the user's name.  The one who downloads
 * expects exactly this key, so nobody between the two can read or change what is transferred.
 * (The server could publish a wrong fingerprint, or none:  whoever runs it has to be trusted.)
 *
 * The one who sends the files always is the TLS server, no matter who connects to whom.  He
 * sees from the first bytes whether the other one uses TLS, so older versions and other
 * programs, that know nothing about all this, can still download from him.
 */

// How secure a connection turned out to be.  Set by the network thread, read by the window.
class TransferSecurityState : public muscle::RefCountable
{
public:
   enum {UNKNOWN, PLAIN, ENCRYPTED, REFUSED};

   TransferSecurityState() : _state(UNKNOWN) {/* empty */}

   void Set(int32 state) {atomic_set(&_state, state);}
   int32 Get() const {return atomic_get(const_cast<int32 *>(&_state));}

private:
   int32 _state;
};
typedef muscle::Ref<TransferSecurityState> TransferSecurityStateRef;

// Reads our key from the given file, or makes a new one and saves it there
status_t InitTransferKey(const char * path);

// Returns the fingerprint of our key, or an empty string if we can't encrypt anything
const muscle::String & GetTransferKeyFingerprint();

// Returns true iff (fingerprint) looks like something that GetTransferKeyFingerprint() returned
bool IsTransferKeyFingerprint(const muscle::String & fingerprint);

/* Returns a session for a connection over which we send files.
 * @param requireEncryption if true, a peer who doesn't use encryption is disconnected
 */
muscle::ThreadWorkerSessionRef CreateSendingSession(bool requireEncryption, const TransferSecurityStateRef & state);

/* Returns a session for a connection over which we receive files.
 * @param fingerprint of the sender's key.  If this is empty, the connection isn't encrypted.
 */
muscle::ThreadWorkerSessionRef CreateReceivingSession(const muscle::String & fingerprint, const TransferSecurityStateRef & state);

// Like CreateReceivingSession(), but for a sender who connects to us
muscle::ThreadWorkerSessionFactoryRef CreateReceivingSessionFactory(const muscle::String & fingerprint, const TransferSecurityStateRef & state);

/* Sends one message to a peer who has just connected to us, and closes the connection, without
 * making the caller wait.  Finds out by itself whether the peer uses encryption.
 */
void SendAndHangUp(const muscle::ConstSocketRef & socket, const muscle::Message & msg);

};  // end namespace beshare

#endif
