/*
 * What the payload conf_net.c (the app) and the runner side r_net.c (the client)
 * of C-NET agree on: the variants, the peer messages and the exit codes.
 *
 * Variants (conf:variant=<name>):
 *   main         every payload test of C-NET. It is also what a run without the
 *                argument does (the host runner, a run by hand). The runner serves
 *                it with AAR_SERVEF_NET
 *   policy       run without AAR_SERVEF_NET: the app calls net_socket, net_resolve
 *                and net_poll and ends with CONF_NET_OK when every one of them
 *                returned AAR_E_ACCES
 *   stop-recv    the app opens a connected pair of loopback sockets, tells the
 *   stop-accept  runner (CONF_NET_PARKED) and parks in a recv, an accept or a poll
 *   stop-poll    that nothing can end. The runner stops the app CONF_NET_STOP_MS
 *                after the message. The app ends with CONF_NET_OK when the call
 *                returned AAR_E_IO, not before the stop and not long after it
 *   leak         the app opens a listening TCP socket and a bound UDP socket,
 *                reports their ports with CONF_NET_PORT and ends without
 *                closing them
 *   leak2        the app binds the two ports of the leak run again (conf:tcp=<port>,
 *                conf:udp=<port>) and ends with CONF_NET_OK when it can
 *
 * A message is 32 bytes: bytes 0 to 15 the keyword (zero padded), then the 32-bit
 * words little-endian from byte 16.
 *
 * SPDX-License-Identifier: MIT
 */
#ifndef AAR_CONF_NET_H
#define AAR_CONF_NET_H

#define CONF_NET_VARIANT_MAIN        "main"
#define CONF_NET_VARIANT_POLICY      "policy"
#define CONF_NET_VARIANT_STOP_RECV   "stop-recv"
#define CONF_NET_VARIANT_STOP_ACCEPT "stop-accept"
#define CONF_NET_VARIANT_STOP_POLL   "stop-poll"
#define CONF_NET_VARIANT_LEAK        "leak"
#define CONF_NET_VARIANT_LEAK2       "leak2"

/* CONF_NET_PORT: w0 the TCP port, w1 the UDP port, both in host order. */
#define CONF_NET_PORT   "CONF-NET-PORT"
/* CONF_NET_PARKED: the app is about to call a net_* function that parks for good. */
#define CONF_NET_PARKED "CONF-NET-PARKED"

#define CONF_NET_ARG_TCP "conf:tcp"
#define CONF_NET_ARG_UDP "conf:udp"

/* The runner stops the app this long after CONF_NET_PARKED; the app wants at
 * least CONF_NET_STOP_MIN_MS between its message and the end of the call, and at
 * most CONF_NET_STOP_MAX_MS. */
#define CONF_NET_STOP_MS     1500u
#define CONF_NET_STOP_MIN_MS 1200u
#define CONF_NET_STOP_MAX_MS 20000u

/* Exit codes of the variants other than main. */
enum conf_net_exit {
    CONF_NET_OK = 0,
    CONF_NET_POLICY_SERVED = 1,   /* a call was served although the client's policy refuses it */
    CONF_NET_POLICY_CODE = 2,     /* a call failed with a code other than AAR_E_ACCES */
    CONF_NET_SETUP = 3,           /* the sockets of the test could not be made */
    CONF_NET_STOP_RETURNED = 4,   /* the parked call returned before the stop */
    CONF_NET_STOP_CODE = 5,       /* it returned a code other than AAR_E_IO after the stop */
    CONF_NET_STOP_LATE = 6,       /* AAR_E_IO came more than CONF_NET_STOP_MAX_MS after the message */
    CONF_NET_STOP_PEER = 7,       /* the message to the runner could not be sent */
    CONF_NET_LEAK_INUSE = 8,      /* a port of the earlier run is still bound: its sockets were not closed */
    CONF_NET_LEAK_BIND = 9,       /* a bind failed for another reason */
    CONF_NET_NO_GROUP = 11,       /* the runtime does not declare AAR_GROUP_NET */
    CONF_NET_BAD_VARIANT = 12
};

#endif
