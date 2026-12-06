.class public Lcom/ext/networkplugin/NetworkManager;
.super Landroid/app/Fragment;
.source "NetworkManager.java"

# Online VS: same JNI surface that libBattleCore calls, but the Bluetooth
# link is replaced by VsLink (a WebSocket to /v2/vs/ws on the game server,
# see vs_ws.py). "Devices" in the list are rooms hosted on the server;
# StartServer hosts a room, connect(i) joins room i. The original Bluetooth version is kept in
# tekken-server/build/backup-networkplugin-orig.


# instance fields
.field public BufferForReceive:[B

.field public BufferForSend:[B

.field private errorCode:I

.field private link:Lcom/ext/networkplugin/VsLink;

.field private m_free_buf:Ljava/util/concurrent/ConcurrentLinkedQueue;

.field private m_recv_buf:Ljava/util/concurrent/ConcurrentLinkedDeque;


# direct methods
.method constructor <init>()V
    .locals 4

    const/16 v3, 0x400

    const/4 v0, 0x0

    invoke-direct {p0}, Landroid/app/Fragment;-><init>()V

    const/4 v1, -0x1

    iput v1, p0, Lcom/ext/networkplugin/NetworkManager;->errorCode:I

    const/4 v1, 0x0

    iput-object v1, p0, Lcom/ext/networkplugin/NetworkManager;->link:Lcom/ext/networkplugin/VsLink;

    new-instance v1, Ljava/util/concurrent/ConcurrentLinkedDeque;

    invoke-direct {v1}, Ljava/util/concurrent/ConcurrentLinkedDeque;-><init>()V

    iput-object v1, p0, Lcom/ext/networkplugin/NetworkManager;->m_recv_buf:Ljava/util/concurrent/ConcurrentLinkedDeque;

    new-instance v1, Ljava/util/concurrent/ConcurrentLinkedQueue;

    invoke-direct {v1}, Ljava/util/concurrent/ConcurrentLinkedQueue;-><init>()V

    iput-object v1, p0, Lcom/ext/networkplugin/NetworkManager;->m_free_buf:Ljava/util/concurrent/ConcurrentLinkedQueue;

    :goto_0
    const/16 v1, 0x40

    if-ge v0, v1, :cond_0

    iget-object v1, p0, Lcom/ext/networkplugin/NetworkManager;->m_free_buf:Ljava/util/concurrent/ConcurrentLinkedQueue;

    new-instance v2, Lcom/ext/networkplugin/BufferWithSize;

    invoke-direct {v2}, Lcom/ext/networkplugin/BufferWithSize;-><init>()V

    invoke-virtual {v1, v2}, Ljava/util/concurrent/ConcurrentLinkedQueue;->add(Ljava/lang/Object;)Z

    add-int/lit8 v0, v0, 0x1

    goto :goto_0

    :cond_0
    new-array v0, v3, [B

    iput-object v0, p0, Lcom/ext/networkplugin/NetworkManager;->BufferForSend:[B

    new-array v0, v3, [B

    iput-object v0, p0, Lcom/ext/networkplugin/NetworkManager;->BufferForReceive:[B

    return-void
.end method


# virtual methods
.method public AddRecvData(Lcom/ext/networkplugin/BufferWithSize;)V
    .locals 1

    iget-object v0, p0, Lcom/ext/networkplugin/NetworkManager;->m_recv_buf:Ljava/util/concurrent/ConcurrentLinkedDeque;

    invoke-virtual {v0, p1}, Ljava/util/concurrent/ConcurrentLinkedDeque;->add(Ljava/lang/Object;)Z

    return-void
.end method

.method public Cleanup()V
    .locals 2

    const-string v0, "Cleanup"

    const/4 v1, 0x0

    invoke-static {v0, v1}, Lcom/ext/networkplugin/NetworkManager;->dbg(Ljava/lang/String;I)V


    invoke-virtual {p0}, Lcom/ext/networkplugin/NetworkManager;->CloseSocket()V

    return-void
.end method

.method public CloseSocket()V
    .locals 1

    iget-object v0, p0, Lcom/ext/networkplugin/NetworkManager;->link:Lcom/ext/networkplugin/VsLink;

    if-eqz v0, :cond_0

    invoke-virtual {v0}, Lcom/ext/networkplugin/VsLink;->shutdown()V

    const/4 v0, 0x0

    iput-object v0, p0, Lcom/ext/networkplugin/NetworkManager;->link:Lcom/ext/networkplugin/VsLink;

    :cond_0
    return-void
.end method

.method public DiscoverDevices()V
    .locals 2

    const-string v0, "DiscoverDevices"

    const/4 v1, 0x0

    invoke-static {v0, v1}, Lcom/ext/networkplugin/NetworkManager;->dbg(Ljava/lang/String;I)V


    iget-object v0, p0, Lcom/ext/networkplugin/NetworkManager;->link:Lcom/ext/networkplugin/VsLink;

    if-eqz v0, :cond_0

    invoke-virtual {v0}, Lcom/ext/networkplugin/VsLink;->refresh()V

    :cond_0
    return-void
.end method

.method public EnableBluetoothAdapter()Z
    .locals 2

    const-string v0, "EnableBluetoothAdapter"

    const/4 v1, 0x0

    invoke-static {v0, v1}, Lcom/ext/networkplugin/NetworkManager;->dbg(Ljava/lang/String;I)V


    const/4 v0, 0x1

    return v0
.end method

.method EndDiscover()V
    .locals 0

    return-void
.end method

.method public Finalize()V
    .locals 2

    const-string v0, "Finalize"

    const/4 v1, 0x0

    invoke-static {v0, v1}, Lcom/ext/networkplugin/NetworkManager;->dbg(Ljava/lang/String;I)V


    invoke-virtual {p0}, Lcom/ext/networkplugin/NetworkManager;->CloseSocket()V

    return-void
.end method

.method public GetBondedDevices()V
    .locals 0

    return-void
.end method

.method public GetDeviceName(I)Ljava/lang/String;
    .locals 2

    const-string v0, "GetDeviceName"

    invoke-static {v0, p1}, Lcom/ext/networkplugin/NetworkManager;->dbg(Ljava/lang/String;I)V


    iget-object v0, p0, Lcom/ext/networkplugin/NetworkManager;->link:Lcom/ext/networkplugin/VsLink;

    if-nez v0, :cond_0

    const-string v0, "None Receiver"

    return-object v0

    :cond_0
    iget-object v0, v0, Lcom/ext/networkplugin/VsLink;->roomNames:Ljava/util/ArrayList;

    invoke-virtual {v0}, Ljava/util/ArrayList;->size()I

    move-result v1

    if-ltz p1, :cond_none

    if-lt p1, v1, :cond_1

    :cond_none
    const-string v0, "None"

    return-object v0

    :cond_1
    invoke-virtual {v0, p1}, Ljava/util/ArrayList;->get(I)Ljava/lang/Object;

    move-result-object v0

    check-cast v0, Ljava/lang/String;

    return-object v0
.end method

.method public GetErrorCode()I
    .locals 3

    const/4 v1, -0x1

    iget-object v0, p0, Lcom/ext/networkplugin/NetworkManager;->link:Lcom/ext/networkplugin/VsLink;

    if-eqz v0, :cond_0

    iget v2, v0, Lcom/ext/networkplugin/VsLink;->error:I

    if-eq v2, v1, :cond_0

    iput v1, v0, Lcom/ext/networkplugin/VsLink;->error:I

    return v2

    :cond_0
    iget v2, p0, Lcom/ext/networkplugin/NetworkManager;->errorCode:I

    iput v1, p0, Lcom/ext/networkplugin/NetworkManager;->errorCode:I

    return v2
.end method

.method public GetFoundedDeviceNum()I
    .locals 2

    iget-object v0, p0, Lcom/ext/networkplugin/NetworkManager;->link:Lcom/ext/networkplugin/VsLink;

    if-nez v0, :cond_0

    const/4 v0, 0x0

    return v0

    :cond_0
    iget-object v0, v0, Lcom/ext/networkplugin/VsLink;->roomNames:Ljava/util/ArrayList;

    invoke-virtual {v0}, Ljava/util/ArrayList;->size()I

    move-result v0

    return v0
.end method

.method public GetFreeBuf()Lcom/ext/networkplugin/BufferWithSize;
    .locals 2

    iget-object v0, p0, Lcom/ext/networkplugin/NetworkManager;->m_free_buf:Ljava/util/concurrent/ConcurrentLinkedQueue;

    invoke-virtual {v0}, Ljava/util/concurrent/ConcurrentLinkedQueue;->poll()Ljava/lang/Object;

    move-result-object v0

    check-cast v0, Lcom/ext/networkplugin/BufferWithSize;

    if-nez v0, :cond_0

    new-instance v0, Lcom/ext/networkplugin/BufferWithSize;

    invoke-direct {v0}, Lcom/ext/networkplugin/BufferWithSize;-><init>()V

    :cond_0
    iget-object v1, v0, Lcom/ext/networkplugin/BufferWithSize;->data:[B

    array-length v1, v1

    iput v1, v0, Lcom/ext/networkplugin/BufferWithSize;->size:I

    return-object v0
.end method

.method public GetMessageToRecvTemp()I
    .locals 6

    const/4 v2, 0x0

    move v1, v2

    :goto_0
    iget-object v0, p0, Lcom/ext/networkplugin/NetworkManager;->m_recv_buf:Ljava/util/concurrent/ConcurrentLinkedDeque;

    invoke-virtual {v0}, Ljava/util/concurrent/ConcurrentLinkedDeque;->isEmpty()Z

    move-result v0

    if-nez v0, :cond_0

    iget-object v0, p0, Lcom/ext/networkplugin/NetworkManager;->m_recv_buf:Ljava/util/concurrent/ConcurrentLinkedDeque;

    invoke-virtual {v0}, Ljava/util/concurrent/ConcurrentLinkedDeque;->poll()Ljava/lang/Object;

    move-result-object v0

    check-cast v0, Lcom/ext/networkplugin/BufferWithSize;

    iget v3, v0, Lcom/ext/networkplugin/BufferWithSize;->size:I

    add-int/2addr v3, v1

    iget-object v4, p0, Lcom/ext/networkplugin/NetworkManager;->BufferForReceive:[B

    array-length v4, v4

    if-le v3, v4, :cond_1

    iget-object v2, p0, Lcom/ext/networkplugin/NetworkManager;->m_recv_buf:Ljava/util/concurrent/ConcurrentLinkedDeque;

    invoke-virtual {v2, v0}, Ljava/util/concurrent/ConcurrentLinkedDeque;->addFirst(Ljava/lang/Object;)V

    :cond_0
    return v1

    :cond_1
    iget-object v3, v0, Lcom/ext/networkplugin/BufferWithSize;->data:[B

    iget-object v4, p0, Lcom/ext/networkplugin/NetworkManager;->BufferForReceive:[B

    iget v5, v0, Lcom/ext/networkplugin/BufferWithSize;->size:I

    invoke-static {v3, v2, v4, v1, v5}, Ljava/lang/System;->arraycopy(Ljava/lang/Object;ILjava/lang/Object;II)V

    iget v3, v0, Lcom/ext/networkplugin/BufferWithSize;->size:I

    add-int/2addr v1, v3

    invoke-virtual {p0, v0}, Lcom/ext/networkplugin/NetworkManager;->PutFreeBuf(Lcom/ext/networkplugin/BufferWithSize;)V

    goto :goto_0
.end method

.method public GetOwnDeviceName()Ljava/lang/String;
    .locals 1

    sget-object v0, Landroid/os/Build;->MODEL:Ljava/lang/String;

    return-object v0
.end method

.method public GetSendQueueSize()I
    .locals 1

    iget-object v0, p0, Lcom/ext/networkplugin/NetworkManager;->link:Lcom/ext/networkplugin/VsLink;

    if-nez v0, :cond_0

    const/4 v0, -0x1

    return v0

    :cond_0
    iget-object v0, v0, Lcom/ext/networkplugin/VsLink;->out:Ljava/util/concurrent/LinkedBlockingQueue;

    invoke-virtual {v0}, Ljava/util/concurrent/LinkedBlockingQueue;->size()I

    move-result v0

    return v0
.end method

.method public HasReceiveData()Z
    .locals 1

    iget-object v0, p0, Lcom/ext/networkplugin/NetworkManager;->m_recv_buf:Ljava/util/concurrent/ConcurrentLinkedDeque;

    invoke-virtual {v0}, Ljava/util/concurrent/ConcurrentLinkedDeque;->isEmpty()Z

    move-result v0

    if-nez v0, :cond_0

    const/4 v0, 0x1

    return v0

    :cond_0
    const/4 v0, 0x0

    return v0
.end method

.method public IsConnected()Z
    .locals 1

    iget-object v0, p0, Lcom/ext/networkplugin/NetworkManager;->link:Lcom/ext/networkplugin/VsLink;

    if-nez v0, :cond_0

    const/4 v0, 0x0

    return v0

    :cond_0
    iget-boolean v0, v0, Lcom/ext/networkplugin/VsLink;->connected:Z

    return v0
.end method

.method public IsDiscovering()Z
    .locals 1

    iget-object v0, p0, Lcom/ext/networkplugin/NetworkManager;->link:Lcom/ext/networkplugin/VsLink;

    if-nez v0, :cond_0

    const/4 v0, 0x0

    return v0

    :cond_0
    iget-boolean v0, v0, Lcom/ext/networkplugin/VsLink;->listPending:Z

    return v0
.end method

.method public IsEnableBluetoothAdapter()Z
    .locals 1

    const/4 v0, 0x1

    return v0
.end method

.method public IsExistBluetoothAdapter()Z
    .locals 1

    const/4 v0, 0x1

    return v0
.end method

.method public IsServerAuthCleared()Z
    .locals 2

    const-string v0, "IsServerAuthCleared"

    const/4 v1, 0x0

    invoke-static {v0, v1}, Lcom/ext/networkplugin/NetworkManager;->dbg(Ljava/lang/String;I)V


    const/4 v0, 0x1

    return v0
.end method

.method public static dbg(Ljava/lang/String;I)V
    .locals 2

    new-instance v0, Ljava/lang/StringBuilder;

    invoke-direct {v0}, Ljava/lang/StringBuilder;-><init>()V

    invoke-virtual {v0, p0}, Ljava/lang/StringBuilder;->append(Ljava/lang/String;)Ljava/lang/StringBuilder;

    const-string v1, " "

    invoke-virtual {v0, v1}, Ljava/lang/StringBuilder;->append(Ljava/lang/String;)Ljava/lang/StringBuilder;

    invoke-virtual {v0, p1}, Ljava/lang/StringBuilder;->append(I)Ljava/lang/StringBuilder;

    invoke-virtual {v0}, Ljava/lang/StringBuilder;->toString()Ljava/lang/String;

    move-result-object v0

    const-string v1, "TekkenVS"

    invoke-static {v1, v0}, Landroid/util/Log;->d(Ljava/lang/String;Ljava/lang/String;)I

    return-void
.end method

.method public Log(Ljava/lang/String;)V
    .locals 1

    const-string v0, "TekkenVS"

    invoke-static {v0, p1}, Landroid/util/Log;->d(Ljava/lang/String;Ljava/lang/String;)I

    return-void
.end method

.method public PutFreeBuf(Lcom/ext/networkplugin/BufferWithSize;)V
    .locals 1

    iget-object v0, p0, Lcom/ext/networkplugin/NetworkManager;->m_free_buf:Ljava/util/concurrent/ConcurrentLinkedQueue;

    invoke-virtual {v0, p1}, Ljava/util/concurrent/ConcurrentLinkedQueue;->add(Ljava/lang/Object;)Z

    return-void
.end method

.method public Search()V
    .locals 0

    invoke-virtual {p0}, Lcom/ext/networkplugin/NetworkManager;->DiscoverDevices()V

    return-void
.end method

.method public SendMessageFromSendTemp(I)V
    .locals 4

    iget-object v0, p0, Lcom/ext/networkplugin/NetworkManager;->link:Lcom/ext/networkplugin/VsLink;

    if-eqz v0, :cond_ret

    if-lez p1, :cond_ret

    iget-object v1, p0, Lcom/ext/networkplugin/NetworkManager;->BufferForSend:[B

    array-length v2, v1

    if-le p1, v2, :cond_fit

    move p1, v2

    :cond_fit
    new-array v2, p1, [B

    const/4 v3, 0x0

    invoke-static {v1, v3, v2, v3, p1}, Ljava/lang/System;->arraycopy(Ljava/lang/Object;ILjava/lang/Object;II)V

    iget-object v0, v0, Lcom/ext/networkplugin/VsLink;->out:Ljava/util/concurrent/LinkedBlockingQueue;

    invoke-virtual {v0, v2}, Ljava/util/concurrent/LinkedBlockingQueue;->add(Ljava/lang/Object;)Z

    :cond_ret
    return-void
.end method

.method public StartClient()V
    .locals 2

    const-string v0, "StartClient"

    const/4 v1, 0x0

    invoke-static {v0, v1}, Lcom/ext/networkplugin/NetworkManager;->dbg(Ljava/lang/String;I)V


    # while hosting, a search only refreshes the room list (like the
    # Bluetooth version, which kept its server thread in StartClient)
    iget-object v0, p0, Lcom/ext/networkplugin/NetworkManager;->link:Lcom/ext/networkplugin/VsLink;

    if-eqz v0, :cond_new

    iget v1, v0, Lcom/ext/networkplugin/VsLink;->mode:I

    const/4 v0, 0x1

    if-ne v1, v0, :cond_new

    invoke-virtual {p0}, Lcom/ext/networkplugin/NetworkManager;->DiscoverDevices()V

    return-void

    :cond_new
    const/4 v0, 0x2

    invoke-virtual {p0, v0}, Lcom/ext/networkplugin/NetworkManager;->startLink(I)V

    return-void
.end method

.method public StartServer()V
    .locals 2

    const-string v0, "StartServer"

    const/4 v1, 0x0

    invoke-static {v0, v1}, Lcom/ext/networkplugin/NetworkManager;->dbg(Ljava/lang/String;I)V


    const/4 v0, 0x1

    invoke-virtual {p0, v0}, Lcom/ext/networkplugin/NetworkManager;->startLink(I)V

    return-void
.end method

.method public startLink(I)V
    .locals 2

    invoke-virtual {p0}, Lcom/ext/networkplugin/NetworkManager;->CloseSocket()V

    iget-object v0, p0, Lcom/ext/networkplugin/NetworkManager;->m_recv_buf:Ljava/util/concurrent/ConcurrentLinkedDeque;

    invoke-virtual {v0}, Ljava/util/concurrent/ConcurrentLinkedDeque;->clear()V

    new-instance v0, Lcom/ext/networkplugin/VsLink;

    sget-object v1, Landroid/os/Build;->MODEL:Ljava/lang/String;

    invoke-direct {v0, p0, p1, v1}, Lcom/ext/networkplugin/VsLink;-><init>(Lcom/ext/networkplugin/NetworkManager;ILjava/lang/String;)V

    iput-object v0, p0, Lcom/ext/networkplugin/NetworkManager;->link:Lcom/ext/networkplugin/VsLink;

    invoke-virtual {v0}, Lcom/ext/networkplugin/VsLink;->start()V

    return-void
.end method

.method public connect(I)V
    .locals 3

    const-string v0, "connect"

    invoke-static {v0, p1}, Lcom/ext/networkplugin/NetworkManager;->dbg(Ljava/lang/String;I)V


    iget-object v0, p0, Lcom/ext/networkplugin/NetworkManager;->link:Lcom/ext/networkplugin/VsLink;

    if-eqz v0, :cond_ret

    iget-object v1, v0, Lcom/ext/networkplugin/VsLink;->roomIds:[I

    if-ltz p1, :cond_ret

    array-length v2, v1

    if-ge p1, v2, :cond_ret

    aget v1, v1, p1

    iget-object p1, p0, Lcom/ext/networkplugin/NetworkManager;->m_recv_buf:Ljava/util/concurrent/ConcurrentLinkedDeque;

    invoke-virtual {p1}, Ljava/util/concurrent/ConcurrentLinkedDeque;->clear()V

    invoke-virtual {v0, v1}, Lcom/ext/networkplugin/VsLink;->join(I)V

    :cond_ret
    return-void
.end method
