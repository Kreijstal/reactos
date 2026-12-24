#ifndef _NETSHELL_APITEST_PRECOMP_H_
#define _NETSHELL_APITEST_PRECOMP_H_

#define COBJMACROS
#include <apitest.h>
#include <winreg.h>
#include <winsock2.h>
#include <iphlpapi.h>
#include <objbase.h>
#include <netcon.h>
#include <setupapi.h>
#include <cfgmgr32.h>
#include <devguid.h>

VOID FreeProperties(NETCON_PROPERTIES *Properties);
ULONG CountEthernetAdapters(VOID);

#endif /* _NETSHELL_APITEST_PRECOMP_H_ */
