
#define STANDALONE
#include <apitest.h>

extern void func_accept(void);
extern void func_acceptinherit(void);
extern void func_acceptexlengths(void);
extern void func_acceptexcancel(void);
extern void func_acceptorder(void);
extern void func_afunix(void);
extern void func_asyncselect(void);
extern void func_bind(void);
extern void func_broadcast(void);
extern void func_cancelrace(void);
extern void func_close(void);
extern void func_closeaddr(void);
extern void func_closerace(void);
extern void func_completion(void);
extern void func_connecttimeout(void);
extern void func_duprace(void);
extern void func_getaddrinfo(void);
extern void func_gethostname(void);
extern void func_GetHostNameW(void);
extern void func_getnameinfo(void);
extern void func_getprotobyname(void);
extern void func_getservbyname(void);
extern void func_getservbyport(void);
extern void func_ioctlsocket(void);
extern void func_nodelay(void);
extern void func_nonblocking(void);
extern void func_nostartup(void);
extern void func_open_osfhandle(void);
extern void func_recv(void);
extern void func_recvtimeout(void);
extern void func_recvwait(void);
extern void func_selectclose(void);
extern void func_send(void);
extern void func_sendbound(void);
extern void func_sendflood(void);
extern void func_sockopt(void);
extern void func_startuphandles(void);
extern void func_streamclose(void);
extern void func_threadexit(void);
extern void func_udpburst(void);
extern void func_udplength(void);
extern void func_udporder(void);
extern void func_WSAAsync(void);
extern void func_WSAIoctl(void);
extern void func_WSARecv(void);
extern void func_WSAStartup(void);

const struct test winetest_testlist[] =
{
    { "accept", func_accept },
    { "acceptinherit", func_acceptinherit },
    { "acceptexcancel", func_acceptexcancel },
    { "acceptexlengths", func_acceptexlengths },
    { "acceptorder", func_acceptorder },
    { "afunix", func_afunix },
    { "asyncselect", func_asyncselect },
    { "bind", func_bind },
    { "broadcast", func_broadcast },
    { "cancelrace", func_cancelrace },
    { "close", func_close },
    { "closeaddr", func_closeaddr },
    { "closerace", func_closerace },
    { "completion", func_completion },
    { "connecttimeout", func_connecttimeout },
    { "duprace", func_duprace },
    { "getaddrinfo", func_getaddrinfo },
    { "gethostname", func_gethostname },
    { "GetHostNameW", func_GetHostNameW },
    { "getnameinfo", func_getnameinfo },
    { "getprotobyname", func_getprotobyname },
    { "getservbyname", func_getservbyname },
    { "getservbyport", func_getservbyport },
    { "ioctlsocket", func_ioctlsocket },
    { "nodelay", func_nodelay },
    { "nonblocking", func_nonblocking },
    { "nostartup", func_nostartup },
    { "open_osfhandle", func_open_osfhandle },
    { "recv", func_recv },
    { "recvtimeout", func_recvtimeout },
    { "recvwait", func_recvwait },
    { "selectclose", func_selectclose },
    { "send", func_send },
    { "sendbound", func_sendbound },
    { "sendflood", func_sendflood },
    { "sockopt", func_sockopt },
    { "startuphandles", func_startuphandles },
    { "streamclose", func_streamclose },
    { "threadexit", func_threadexit },
    { "udpburst", func_udpburst },
    { "udplength", func_udplength },
    { "udporder", func_udporder },
    { "WSAAsync", func_WSAAsync },
    { "WSAIoctl", func_WSAIoctl },
    { "WSARecv", func_WSARecv },
    { "WSAStartup", func_WSAStartup },
    { 0, 0 }
};

