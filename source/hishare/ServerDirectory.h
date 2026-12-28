#ifndef SERVER_DIRECTORY_H
#define SERVER_DIRECTORY_H

#include <Messenger.h>
#include <OS.h>

#include "util/String.h"

namespace beshare {

/* Finding servers that aren't in our list yet, and making sure that what we find is one.
 *
 * There are two sources:  the list that is maintained in HiShare's repository, and other
 * users, who can recommend a server that they are connected to (see ShareWindow).  Nothing
 * from either of them is trusted:  every name goes through IsServerNameValid() first.
 */

#define DEFAULT_SERVER_PORT 2960

// Returns true iff (name) looks like "host.domain" or "1.2.3.4", with or without a ":port"
bool IsServerNameValid(const muscle::String & name);

// Returns false iff the server's name is an address that can't be reached from the internet.
// Doesn't use the network, so it returns true for all host names.
bool MayBePublicServer(const muscle::String & name);

// What the Message that StartServerCheck() sends contains in its "result" field
enum {
   SERVER_CHECK_OK = 0,
   SERVER_CHECK_NOT_PUBLIC,   // others can't reach it over the internet
   SERVER_CHECK_NO_ANSWER     // not found, doesn't answer, or isn't a MUSCLE server
};

/* Connects to the given server, to see whether others can use it.  This is done in a thread of
 * its own.  When it is done, a copy of (reply) is sent to (target), with the outcome in "result".
 */
status_t StartServerCheck(const muscle::String & name, const BMessenger & target, const BMessage & reply);

/* Downloads HiShare's own list of servers, in a thread of its own.  When it is done, a
 * Message with the given what-code is sent to (target), also if the download failed.  It
 * contains the servers to add as "add", and the ones to remove as "remove".
 */
status_t StartServerListDownload(const BMessenger & target, uint32 what);

// Makes the threads of the functions above give up, and waits for them (but not for long)
void StopServerThreads();

};  // end namespace beshare

#endif
