// Verifies the impersonation level seen by an authenticated local RPC server.
// Generate the header and stubs with WIDL for the target Windows architecture.
// widl -b <target> -Oif --prefix-client=Client_ --prefix-server=Server_ -h -c -s rpc-qos.idl
// Compile this file with both generated stubs and link rpcrt4 and advapi32.
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <rpc.h>
#include <stdio.h>
#include <stdlib.h>
#include "rpc-qos.h"

void *__RPC_USER MIDL_user_allocate(size_t bytes) { return malloc(bytes); }
void __RPC_USER MIDL_user_free(void *memory) { free(memory); }

LONG __cdecl Server_ReadLevel(handle_t binding, ULONG *level)
{
    RPC_STATUS status = RpcImpersonateClient(binding);
    if (status) return status;
    HANDLE token = NULL;
    SECURITY_IMPERSONATION_LEVEL type;
    DWORD bytes = 0;
    if (OpenThreadToken(GetCurrentThread(), TOKEN_QUERY, TRUE, &token) &&
        GetTokenInformation(token, TokenImpersonationLevel, &type, sizeof(type), &bytes)) *level = type;
    else status = GetLastError();
    if (token) CloseHandle(token);
    const RPC_STATUS revert = RpcRevertToSelf();
    return status ? status : revert;
}

static BOOL probe(RPC_WSTR bindingString, DWORD requested, ULONG expected)
{
    RPC_BINDING_HANDLE binding = NULL;
    RPC_STATUS status = RpcBindingFromStringBindingW(bindingString, &binding);
    RPC_SECURITY_QOS qos = {RPC_C_SECURITY_QOS_VERSION, RPC_C_QOS_CAPABILITIES_DEFAULT, RPC_C_QOS_IDENTITY_STATIC, requested};
    if (!status)
        status = RpcBindingSetAuthInfoExW(binding, NULL, RPC_C_AUTHN_LEVEL_PKT_PRIVACY,
                                          RPC_C_AUTHN_WINNT, NULL, 0, &qos);
    printf("binding requested=%lu setup=%ld\n", requested, status);
    ULONG reported = 0xffff;
    if (!status) status = Client_ReadLevel(binding, &reported);
    printf("requested=%lu expected=%lu actual=%lu status=%ld\n", requested, expected, reported, status);
    if (binding) RpcBindingFree(&binding);
    return !status && expected == reported;
}

int main(void)
{
    setvbuf(stdout, NULL, _IONBF, 0);
    wchar_t endpoint[64];
    swprintf(endpoint, 64, L"PW-QoS-Test-%lu", GetCurrentProcessId());
    RPC_WSTR protseq = (RPC_WSTR)L"ncalrpc";
    RPC_STATUS status = RpcServerUseProtseqEpW(protseq, 4, (RPC_WSTR)endpoint, NULL);
    if (!status) status = RpcServerRegisterAuthInfoW(NULL, RPC_C_AUTHN_WINNT, NULL, NULL);
    if (!status) status = RpcServerRegisterIf(Server_PwValidationQos_v1_0_s_ifspec, NULL, NULL);
    if (!status) status = RpcServerListen(1, 4, TRUE);
    printf("server=%ld\n", status);
    if (status) return 2;
    RPC_WSTR bindingString = NULL;
    status = RpcStringBindingComposeW(NULL, protseq, NULL, (RPC_WSTR)endpoint, NULL, &bindingString);
    if (status) return 3;
    const BOOL impersonate = probe(bindingString, RPC_C_IMP_LEVEL_IMPERSONATE, SecurityImpersonation);
    const BOOL identify = probe(bindingString, RPC_C_IMP_LEVEL_IDENTIFY, SecurityIdentification);
    RpcStringFreeW(&bindingString);
    RpcMgmtStopServerListening(NULL);
    RpcServerUnregisterIf(NULL, NULL, TRUE);
    return impersonate && identify ? 0 : 1;
}
