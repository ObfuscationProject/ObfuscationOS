#ifndef OK_LOGIN_REGISTER_H
#define OK_LOGIN_REGISTER_H

/* Tell sessiond (docs/SEAT_SESSION.md) about the console session this process
 * leads, as the user it now is: sessiond takes the identity from the socket
 * peer, never from the request. The console login does not depend on it:
 * without sessiond, with a full table or after two seconds without an answer
 * the login goes on. Returns 1 when the session was registered. */
int ok_login_register_session(void);

#endif
