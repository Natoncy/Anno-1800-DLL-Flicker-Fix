; Forwarding stubs for the real System32\d3d12.dll exports.
; Every stub jumps through g_real[index]; on first use it calls ResolveReal (which loads the real DLL)
; while preserving the argument registers. D3D12CreateDevice is wrapped in C++ instead (dllmain.cpp).

EXTERN ResolveReal:PROC
EXTERN g_real:QWORD

.code

FORWARD MACRO stubName, slot
    LOCAL resolve, missing
stubName PROC
    mov     rax, qword ptr [g_real + slot*8]
    test    rax, rax
    jz      resolve
    jmp     rax
resolve:
    push    rcx
    push    rdx
    push    r8
    push    r9
    sub     rsp, 68h                    ; shadow space + 4 saved xmm registers, keeps rsp 16-byte aligned
    movdqu  xmmword ptr [rsp+20h], xmm0
    movdqu  xmmword ptr [rsp+30h], xmm1
    movdqu  xmmword ptr [rsp+40h], xmm2
    movdqu  xmmword ptr [rsp+50h], xmm3
    call    ResolveReal
    movdqu  xmm0, xmmword ptr [rsp+20h]
    movdqu  xmm1, xmmword ptr [rsp+30h]
    movdqu  xmm2, xmmword ptr [rsp+40h]
    movdqu  xmm3, xmmword ptr [rsp+50h]
    add     rsp, 68h
    pop     r9
    pop     r8
    pop     rdx
    pop     rcx
    mov     rax, qword ptr [g_real + slot*8]
    test    rax, rax
    jz      missing
    jmp     rax
missing:
    mov     eax, 80004001h              ; E_NOTIMPL
    ret
stubName ENDP
ENDM

FORWARD Stub_Ordinal99, 0
FORWARD Stub_SetAppCompatStringPointer, 1
FORWARD Stub_D3D12GetDebugInterface, 3
FORWARD Stub_D3D12CoreCreateLayeredDevice, 4
FORWARD Stub_D3D12CoreGetLayeredDeviceSize, 5
FORWARD Stub_D3D12CoreRegisterLayers, 6
FORWARD Stub_D3D12CreateRootSignatureDeserializer, 7
FORWARD Stub_D3D12CreateVersionedRootSignatureDeserializer, 8
FORWARD Stub_D3D12EnableExperimentalFeatures, 10
FORWARD Stub_D3D12GetInterface, 11
FORWARD Stub_D3D12PIXEventsReplaceBlock, 12
FORWARD Stub_D3D12PIXGetThreadInfo, 13
FORWARD Stub_D3D12PIXNotifyWakeFromFenceSignal, 14
FORWARD Stub_D3D12PIXReportCounter, 15
FORWARD Stub_D3D12SerializeRootSignature, 16
FORWARD Stub_D3D12SerializeVersionedRootSignature, 17
FORWARD Stub_GetBehaviorValue, 18

END
