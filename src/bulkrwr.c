/*++

Derived from the Microsoft usbsamp KMDF sample (MS-PL). See LICENSE.

Module Name:

    bulkrwr.c

Abstract:

    Bulk / interrupt / bulk-stream reads and writes (direct I/O).

    For SuperSpeed bulk endpoints whose companion descriptor advertises
    MaxStreams > 0, user mode appends a UsbStreamRequest to the data buffer
    (see public.h). The trailer selects the stream ID and the per-URB length.
    The trailer is never sent on the wire and is not counted in the
    returned byte count.

    Requests are split into sequential stages of at most StageMax bytes.
    A short stage ends the request (short packet semantics).

Environment:

    Kernel mode

--*/

#include "private.h"

//
// Sends the formatted request unless EvtIoStop has marked it as stopping.
// If EvtIoStop runs between the check and the send, its cancel finds
// nothing in flight, so the flag is checked again after sending. The
// reference keeps the request valid if it completes inline.
//
static
BOOLEAN
SendStage(
    _In_ WDFREQUEST         Request,
    _In_ WDFUSBPIPE         Pipe,
    _In_ PREQUEST_CONTEXT   RwContext,
    _Out_ NTSTATUS         *Status
    )
{
    if (InterlockedCompareExchange(&RwContext->Stopping, 0, 0) != 0) {
        *Status = STATUS_CANCELLED;
        return FALSE;
    }

    WdfObjectReference(Request);

    if (!WdfRequestSend(Request, WdfUsbTargetPipeGetIoTarget(Pipe), WDF_NO_SEND_OPTIONS)) {
        *Status = WdfRequestGetStatus(Request);
        WdfObjectDereference(Request);
        return FALSE;
    }

    if (InterlockedCompareExchange(&RwContext->Stopping, 0, 0) != 0) {
        WdfRequestCancelSentRequest(Request);
    }

    WdfObjectDereference(Request);
    *Status = STATUS_PENDING;
    return TRUE;
}

static
NTSTATUS
ReadStreamTrailer(
    _In_ PMDL                RequestMdl,
    _In_ ULONG               TotalLength,
    _Out_ UsbStreamRequest  *Trailer
    )
{
    PMDL     trailerMdl;
    PUCHAR   trailerVa;
    PUCHAR   systemVa;

    trailerVa = (PUCHAR)MmGetMdlVirtualAddress(RequestMdl) + TotalLength - sizeof(UsbStreamRequest);

    trailerMdl = IoAllocateMdl(trailerVa, sizeof(UsbStreamRequest), FALSE, FALSE, NULL);
    if (trailerMdl == NULL) {
        return STATUS_INSUFFICIENT_RESOURCES;
    }

    IoBuildPartialMdl(RequestMdl, trailerMdl, trailerVa, sizeof(UsbStreamRequest));

    systemVa = (PUCHAR)MmGetSystemAddressForMdlSafe(trailerMdl, NormalPagePriority | MdlMappingNoExecute);
    if (systemVa == NULL) {
        IoFreeMdl(trailerMdl);
        return STATUS_INSUFFICIENT_RESOURCES;
    }

    RtlCopyMemory(Trailer, systemVa, sizeof(UsbStreamRequest));

    MmPrepareMdlForReuse(trailerMdl);
    IoFreeMdl(trailerMdl);

    return STATUS_SUCCESS;
}


VOID
ReadWriteBulkEndPoints(
    _In_ WDFQUEUE         Queue,
    _In_ WDFREQUEST       Request,
    _In_ ULONG            Length,
    _In_ WDF_REQUEST_TYPE RequestType
    )
{
    PMDL                    newMdl = NULL, requestMdl = NULL;
    PURB                    urb = NULL;
    WDFMEMORY               urbMemory;
    ULONG                   totalLength = Length;
    ULONG                   stageLength = 0;
    ULONG                   stageMax = MAX_BULK_STAGE_SIZE;
    ULONG                   urbFlags = 0;
    NTSTATUS                status;
    ULONG_PTR               virtualAddress = 0;
    PREQUEST_CONTEXT        rwContext = NULL;
    PFILE_CONTEXT           fileContext = NULL;
    WDFUSBPIPE              pipe;
    WDF_USB_PIPE_INFORMATION   pipeInfo;
    WDF_OBJECT_ATTRIBUTES   objectAttribs;
    USBD_PIPE_HANDLE        usbdPipeHandle;
    PDEVICE_CONTEXT         deviceContext;
    PPIPE_CONTEXT           pipeContext;
    UsbStreamRequest        trailer;
    ULONG                   streamMaxTransfer = 0;

    deviceContext = GetDeviceContext(WdfIoQueueGetDevice(Queue));

    if ((RequestType != WdfRequestTypeRead) &&
        (RequestType != WdfRequestTypeWrite)) {
        status = STATUS_INVALID_PARAMETER;
        goto Exit;
    }

    fileContext = GetFileContext(WdfRequestGetFileObject(Request));
    pipe = fileContext->Pipe;
    pipeContext = GetPipeContext(pipe);
    WDF_USB_PIPE_INFORMATION_INIT(&pipeInfo);
    WdfUsbTargetPipeGetInformation(pipe, &pipeInfo);

    if ((WdfUsbPipeTypeBulk != pipeInfo.PipeType) &&
            (WdfUsbPipeTypeInterrupt != pipeInfo.PipeType)) {
        status = STATUS_INVALID_DEVICE_REQUEST;
        goto Exit;
    }

    rwContext = GetRequestContext(Request);

    if (RequestType == WdfRequestTypeRead) {
        status = WdfRequestRetrieveOutputWdmMdl(Request, &requestMdl);
        if (!NT_SUCCESS(status)) {
            goto Exit;
        }
        urbFlags |= USBD_TRANSFER_DIRECTION_IN;
        rwContext->Read = TRUE;
    }
    else {
        status = WdfRequestRetrieveInputWdmMdl(Request, &requestMdl);
        if (!NT_SUCCESS(status)) {
            goto Exit;
        }
        urbFlags |= USBD_TRANSFER_DIRECTION_OUT;
        rwContext->Read = FALSE;
    }

    urbFlags |= USBD_SHORT_TRANSFER_OK;
    virtualAddress = (ULONG_PTR) MmGetMdlVirtualAddress(requestMdl);
    usbdPipeHandle = WdfUsbTargetPipeWdmGetPipeHandle(pipe);

    if (WdfUsbPipeTypeBulk == pipeInfo.PipeType && pipeContext->DescriptorHasStreams) {

        if (totalLength <= sizeof(UsbStreamRequest)) {
            UsbSamp_DbgPrint(1, ("Stream request too small: %u\n", totalLength));
            status = STATUS_INVALID_PARAMETER;
            goto Exit;
        }

        status = ReadStreamTrailer(requestMdl, totalLength, &trailer);
        if (!NT_SUCCESS(status)) {
            goto Exit;
        }

        totalLength -= sizeof(UsbStreamRequest);

        if (pipeContext->StreamConfigured == FALSE) {
            UsbSamp_DbgPrint(1, ("Stream I/O on endpoint 0x%02X but streams are not open\n", pipeInfo.EndpointAddress));
            status = STATUS_NOT_SUPPORTED;
            goto Exit;
        }

        usbdPipeHandle = GetStreamPipeHandleForStreamId(pipe, trailer.StreamId, &streamMaxTransfer);
        if (usbdPipeHandle == NULL) {
            UsbSamp_DbgPrint(1, ("Invalid stream id %u on endpoint 0x%02X\n", trailer.StreamId, pipeInfo.EndpointAddress));
            status = STATUS_INVALID_PARAMETER;
            goto Exit;
        }

        if (streamMaxTransfer < stageMax) {
            stageMax = streamMaxTransfer;
        }

        if (trailer.LengthPerRequest != USB_STREAM_AUTO_LENGTH_PER_REQUEST &&
            trailer.LengthPerRequest < stageMax) {
            stageMax = trailer.LengthPerRequest;
        }
    }

    if (totalLength > deviceContext->MaximumTransferSize) {
        UsbSamp_DbgPrint(1, ("Transfer length %u > MaximumTransferSize %u\n",
                             totalLength, deviceContext->MaximumTransferSize));
        status = STATUS_INVALID_PARAMETER;
        goto Exit;
    }

    stageLength = (totalLength > stageMax) ? stageMax : totalLength;

    //
    // Size the partial MDL so it can describe any stage at any page offset.
    //
    newMdl = IoAllocateMdl((PVOID) virtualAddress,
                           (ULONG)ROUND_TO_PAGES(stageMax) + PAGE_SIZE,
                           FALSE,
                           FALSE,
                           NULL);

    if (newMdl == NULL) {
        status = STATUS_INSUFFICIENT_RESOURCES;
        goto Exit;
    }

    IoBuildPartialMdl(requestMdl,
                      newMdl,
                      (PVOID) virtualAddress,
                      stageLength);

    WDF_OBJECT_ATTRIBUTES_INIT(&objectAttribs);
    objectAttribs.ParentObject = Request;

    status = WdfUsbTargetDeviceCreateUrb(deviceContext->WdfUsbTargetDevice,
                             &objectAttribs,
                             &urbMemory,
                             &urb);

    if (!NT_SUCCESS(status)) {
        goto Exit;
    }

    UsbBuildInterruptOrBulkTransferRequest(urb,
                                           sizeof(struct _URB_BULK_OR_INTERRUPT_TRANSFER),
                                           usbdPipeHandle,
                                           NULL,
                                           newMdl,
                                           stageLength,
                                           urbFlags,
                                           NULL);

    status = WdfUsbTargetPipeFormatRequestForUrb(pipe, Request, urbMemory, NULL);
    if (!NT_SUCCESS(status)) {
        status = STATUS_INSUFFICIENT_RESOURCES;
        goto Exit;
    }

    WdfRequestSetCompletionRoutine(Request, UsbSamp_EvtReadWriteCompletion, deviceContext);

    rwContext->UrbMemory       = urbMemory;
    rwContext->Mdl             = newMdl;
    rwContext->Length          = totalLength - stageLength;
    rwContext->Numxfer         = 0;
    rwContext->VirtualAddress  = virtualAddress + stageLength;
    rwContext->StageMax        = stageMax;
    rwContext->LastStageLength = stageLength;
    rwContext->UsbdPipeHandle  = usbdPipeHandle;

    if (!SendStage(Request, pipe, rwContext, &status)) {
        NT_ASSERT(!NT_SUCCESS(status));
        rwContext->Mdl = NULL;
    }

Exit:
    if (!NT_SUCCESS(status)) {
        WdfRequestCompleteWithInformation(Request, status, 0);

        if (newMdl != NULL) {
            IoFreeMdl(newMdl);
        }
    }

    return;
}


VOID
UsbSamp_EvtReadWriteCompletion(
    _In_ WDFREQUEST                  Request,
    _In_ WDFIOTARGET                 Target,
    PWDF_REQUEST_COMPLETION_PARAMS   CompletionParams,
    _In_ WDFCONTEXT                  Context
    )
/*++

Routine Description:

    Completion routine for bulk/stream reads and writes. Re-circulates the
    request for the next stage until the whole buffer is transferred or a
    stage completes short.

--*/
{
    PMDL                    requestMdl;
    WDFUSBPIPE              pipe;
    ULONG                   stageLength;
    NTSTATUS                status;
    PREQUEST_CONTEXT        rwContext;
    PURB                    urb;
    ULONG                   bytesReadWritten;
    PDEVICE_CONTEXT         deviceContext;
    ULONG                   urbFlags;

    rwContext = GetRequestContext(Request);
    deviceContext = Context;

    pipe = (WDFUSBPIPE) Target;
    status = CompletionParams->IoStatus.Status;

    if (!NT_SUCCESS(status)) {
        //
        // Reset the pipe at PASSIVE_LEVEL unless the request was cancelled.
        //
        if (status != STATUS_CANCELLED) {
            QueuePassiveLevelCallback(WdfIoTargetGetDevice(Target), pipe);
        }
        WdfRequestSetInformation(Request, rwContext->Numxfer);
        goto End;
    }

    urb = (PURB) WdfMemoryGetBuffer(rwContext->UrbMemory, NULL);
    bytesReadWritten = urb->UrbBulkOrInterruptTransfer.TransferBufferLength;
    rwContext->Numxfer += bytesReadWritten;

    if (rwContext->Length == 0 || bytesReadWritten < rwContext->LastStageLength) {
        WdfRequestSetInformation(Request, rwContext->Numxfer);
        goto End;
    }

    if (InterlockedCompareExchange(&rwContext->Stopping, 0, 0) != 0) {
        status = (rwContext->Numxfer != 0) ? STATUS_SUCCESS : STATUS_CANCELLED;
        WdfRequestSetInformation(Request, rwContext->Numxfer);
        goto End;
    }

    stageLength = (rwContext->Length > rwContext->StageMax) ? rwContext->StageMax : rwContext->Length;

    MmPrepareMdlForReuse(rwContext->Mdl);

    if (rwContext->Read) {
        status = WdfRequestRetrieveOutputWdmMdl(Request, &requestMdl);
    }
    else {
        status = WdfRequestRetrieveInputWdmMdl(Request, &requestMdl);
    }

    if (!NT_SUCCESS(status)) {
        WdfRequestSetInformation(Request, rwContext->Numxfer);
        goto End;
    }

    IoBuildPartialMdl(requestMdl,
                      rwContext->Mdl,
                      (PVOID) rwContext->VirtualAddress,
                      stageLength);

    urbFlags = USBD_SHORT_TRANSFER_OK |
               (rwContext->Read ? USBD_TRANSFER_DIRECTION_IN : USBD_TRANSFER_DIRECTION_OUT);

    UsbBuildInterruptOrBulkTransferRequest(urb,
                                           sizeof(struct _URB_BULK_OR_INTERRUPT_TRANSFER),
                                           rwContext->UsbdPipeHandle,
                                           NULL,
                                           rwContext->Mdl,
                                           stageLength,
                                           urbFlags,
                                           NULL);

    rwContext->VirtualAddress  += stageLength;
    rwContext->Length          -= stageLength;
    rwContext->LastStageLength  = stageLength;

    status = WdfUsbTargetPipeFormatRequestForUrb(pipe,
                                Request,
                                rwContext->UrbMemory,
                                NULL);
    if (!NT_SUCCESS(status)) {
        status = STATUS_INSUFFICIENT_RESOURCES;
        WdfRequestSetInformation(Request, rwContext->Numxfer);
        goto End;
    }

    WdfRequestSetCompletionRoutine(Request, UsbSamp_EvtReadWriteCompletion, deviceContext);

    if (!SendStage(Request, pipe, rwContext, &status)) {
        if (status == STATUS_CANCELLED && rwContext->Numxfer != 0) {
            status = STATUS_SUCCESS;
        }
        WdfRequestSetInformation(Request, rwContext->Numxfer);
        goto End;
    }

    return;

End:
    if (rwContext->Mdl != NULL) {
        IoFreeMdl(rwContext->Mdl);
        rwContext->Mdl = NULL;
    }

    WdfRequestComplete(Request, status);

    return;
}


VOID
UsbSamp_EvtReadWriteWorkItem(
    _In_ WDFWORKITEM  WorkItem
    )
{
    PWORKITEM_CONTEXT pItemContext;
    NTSTATUS status;

    pItemContext = GetWorkItemContext(WorkItem);

    status = ResetPipe(pItemContext->Pipe);
    if (!NT_SUCCESS(status)) {

        UsbSamp_DbgPrint(1, ("ResetPipe failed 0x%x\n", status));

        status = ResetDevice(pItemContext->Device);
        if (!NT_SUCCESS(status)) {
            UsbSamp_DbgPrint(1, ("ResetDevice failed 0x%x\n", status));
        }
    }

    WdfObjectDelete(WorkItem);

    return;
}


NTSTATUS
QueuePassiveLevelCallback(
    _In_ WDFDEVICE    Device,
    _In_ WDFUSBPIPE   Pipe
    )
/*++

Routine Description:

    Queues a work item so the pipe reset runs at PASSIVE_LEVEL.

--*/
{
    NTSTATUS                  status = STATUS_SUCCESS;
    PWORKITEM_CONTEXT         context;
    WDF_OBJECT_ATTRIBUTES     attributes;
    WDF_WORKITEM_CONFIG       workitemConfig;
    WDFWORKITEM               hWorkItem;

    WDF_OBJECT_ATTRIBUTES_INIT(&attributes);
    WDF_OBJECT_ATTRIBUTES_SET_CONTEXT_TYPE(&attributes, WORKITEM_CONTEXT);
    attributes.ParentObject = Device;

    WDF_WORKITEM_CONFIG_INIT(&workitemConfig, UsbSamp_EvtReadWriteWorkItem);

    status = WdfWorkItemCreate(&workitemConfig,
                               &attributes,
                               &hWorkItem);

    if (!NT_SUCCESS(status)) {
        return status;
    }

    context = GetWorkItemContext(hWorkItem);

    context->Device = Device;
    context->Pipe = Pipe;

    WdfWorkItemEnqueue(hWorkItem);

    return STATUS_SUCCESS;
}


VOID
DbgPrintRWContext(
    PREQUEST_CONTEXT rwContext
    )
{
    UNREFERENCED_PARAMETER(rwContext);

    UsbSamp_DbgPrint(3, ("rwContext->UrbMemory       = %p\n", rwContext->UrbMemory));
    UsbSamp_DbgPrint(3, ("rwContext->Mdl             = %p\n", rwContext->Mdl));
    UsbSamp_DbgPrint(3, ("rwContext->Length          = %d\n", rwContext->Length));
    UsbSamp_DbgPrint(3, ("rwContext->Numxfer         = %d\n", rwContext->Numxfer));
    UsbSamp_DbgPrint(3, ("rwContext->VirtualAddress  = %p\n", (PVOID)rwContext->VirtualAddress));
    return;
}
