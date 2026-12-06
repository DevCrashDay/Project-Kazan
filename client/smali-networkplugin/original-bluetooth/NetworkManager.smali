.class public Lcom/ext/networkplugin/NetworkManager;
.super Landroid/app/Fragment;
.source "NetworkManager.java"


# instance fields
.field public BufferForReceive:[B

.field public BufferForSend:[B

.field private discoverableIntent:Landroid/content/Intent;

.field private errorCode:I

.field private mBluetoothAdapter:Landroid/bluetooth/BluetoothAdapter;

.field private mBluetoothReceiver:Lcom/ext/networkplugin/BluetoothReceiver;

.field private mClientThread:Lcom/ext/networkplugin/ClientThread;

.field private mServerThread:Lcom/ext/networkplugin/AcceptThread;

.field private m_free_buf:Ljava/util/concurrent/ConcurrentLinkedQueue;
    .annotation system Ldalvik/annotation/Signature;
        value = {
            "Ljava/util/concurrent/ConcurrentLinkedQueue",
            "<",
            "Lcom/ext/networkplugin/BufferWithSize;",
            ">;"
        }
    .end annotation
.end field

.field private m_is_client:Z

.field private m_is_server:Z

.field private m_recv_buf:Ljava/util/concurrent/ConcurrentLinkedDeque;
    .annotation system Ldalvik/annotation/Signature;
        value = {
            "Ljava/util/concurrent/ConcurrentLinkedDeque",
            "<",
            "Lcom/ext/networkplugin/BufferWithSize;",
            ">;"
        }
    .end annotation
.end field


# direct methods
.method constructor <init>()V
    .locals 4

    .prologue
    const/16 v3, 0x400

    const/4 v0, 0x0

    const/4 v2, 0x0

    .line 490
    invoke-direct {p0}, Landroid/app/Fragment;-><init>()V

    .line 468
    const/4 v1, -0x1

    iput v1, p0, Lcom/ext/networkplugin/NetworkManager;->errorCode:I

    .line 469
    iput-object v2, p0, Lcom/ext/networkplugin/NetworkManager;->mBluetoothAdapter:Landroid/bluetooth/BluetoothAdapter;

    .line 470
    iput-object v2, p0, Lcom/ext/networkplugin/NetworkManager;->mBluetoothReceiver:Lcom/ext/networkplugin/BluetoothReceiver;

    .line 472
    iput-object v2, p0, Lcom/ext/networkplugin/NetworkManager;->mServerThread:Lcom/ext/networkplugin/AcceptThread;

    .line 473
    iput-object v2, p0, Lcom/ext/networkplugin/NetworkManager;->mClientThread:Lcom/ext/networkplugin/ClientThread;

    .line 487
    iput-object v2, p0, Lcom/ext/networkplugin/NetworkManager;->discoverableIntent:Landroid/content/Intent;

    .line 492
    invoke-static {}, Landroid/bluetooth/BluetoothAdapter;->getDefaultAdapter()Landroid/bluetooth/BluetoothAdapter;

    move-result-object v1

    iput-object v1, p0, Lcom/ext/networkplugin/NetworkManager;->mBluetoothAdapter:Landroid/bluetooth/BluetoothAdapter;

    .line 493
    iput-boolean v0, p0, Lcom/ext/networkplugin/NetworkManager;->m_is_server:Z

    .line 494
    iput-boolean v0, p0, Lcom/ext/networkplugin/NetworkManager;->m_is_client:Z

    .line 496
    new-instance v1, Lcom/ext/networkplugin/BluetoothReceiver;

    invoke-direct {v1}, Lcom/ext/networkplugin/BluetoothReceiver;-><init>()V

    iput-object v1, p0, Lcom/ext/networkplugin/NetworkManager;->mBluetoothReceiver:Lcom/ext/networkplugin/BluetoothReceiver;

    .line 498
    new-instance v1, Ljava/util/concurrent/ConcurrentLinkedDeque;

    invoke-direct {v1}, Ljava/util/concurrent/ConcurrentLinkedDeque;-><init>()V

    iput-object v1, p0, Lcom/ext/networkplugin/NetworkManager;->m_recv_buf:Ljava/util/concurrent/ConcurrentLinkedDeque;

    .line 499
    new-instance v1, Ljava/util/concurrent/ConcurrentLinkedQueue;

    invoke-direct {v1}, Ljava/util/concurrent/ConcurrentLinkedQueue;-><init>()V

    iput-object v1, p0, Lcom/ext/networkplugin/NetworkManager;->m_free_buf:Ljava/util/concurrent/ConcurrentLinkedQueue;

    .line 501
    :goto_0
    const/16 v1, 0x40

    if-ge v0, v1, :cond_0

    .line 502
    iget-object v1, p0, Lcom/ext/networkplugin/NetworkManager;->m_free_buf:Ljava/util/concurrent/ConcurrentLinkedQueue;

    new-instance v2, Lcom/ext/networkplugin/BufferWithSize;

    invoke-direct {v2}, Lcom/ext/networkplugin/BufferWithSize;-><init>()V

    invoke-virtual {v1, v2}, Ljava/util/concurrent/ConcurrentLinkedQueue;->add(Ljava/lang/Object;)Z

    .line 501
    add-int/lit8 v0, v0, 0x1

    goto :goto_0

    .line 504
    :cond_0
    new-array v0, v3, [B

    iput-object v0, p0, Lcom/ext/networkplugin/NetworkManager;->BufferForSend:[B

    .line 505
    new-array v0, v3, [B

    iput-object v0, p0, Lcom/ext/networkplugin/NetworkManager;->BufferForReceive:[B

    .line 506
    return-void
.end method


# virtual methods
.method public AddRecvData(Lcom/ext/networkplugin/BufferWithSize;)V
    .locals 1

    .prologue
    .line 591
    iget-object v0, p0, Lcom/ext/networkplugin/NetworkManager;->m_recv_buf:Ljava/util/concurrent/ConcurrentLinkedDeque;

    invoke-virtual {v0, p1}, Ljava/util/concurrent/ConcurrentLinkedDeque;->add(Ljava/lang/Object;)Z

    .line 592
    return-void
.end method

.method public Cleanup()V
    .locals 0

    .prologue
    .line 899
    invoke-virtual {p0}, Lcom/ext/networkplugin/NetworkManager;->EndDiscover()V

    .line 900
    invoke-virtual {p0}, Lcom/ext/networkplugin/NetworkManager;->CloseSocket()V

    .line 901
    return-void
.end method

.method public CloseSocket()V
    .locals 3

    .prologue
    const/4 v2, 0x0

    const/4 v1, 0x0

    .line 877
    iget-object v0, p0, Lcom/ext/networkplugin/NetworkManager;->mServerThread:Lcom/ext/networkplugin/AcceptThread;

    if-eqz v0, :cond_0

    .line 878
    iget-object v0, p0, Lcom/ext/networkplugin/NetworkManager;->mServerThread:Lcom/ext/networkplugin/AcceptThread;

    invoke-virtual {v0}, Lcom/ext/networkplugin/AcceptThread;->cancel()V

    .line 879
    iput-object v2, p0, Lcom/ext/networkplugin/NetworkManager;->mServerThread:Lcom/ext/networkplugin/AcceptThread;

    .line 882
    :cond_0
    iget-object v0, p0, Lcom/ext/networkplugin/NetworkManager;->mClientThread:Lcom/ext/networkplugin/ClientThread;

    if-eqz v0, :cond_1

    .line 883
    iget-object v0, p0, Lcom/ext/networkplugin/NetworkManager;->mClientThread:Lcom/ext/networkplugin/ClientThread;

    invoke-virtual {v0}, Lcom/ext/networkplugin/ClientThread;->cancel()V

    .line 884
    iput-object v2, p0, Lcom/ext/networkplugin/NetworkManager;->mClientThread:Lcom/ext/networkplugin/ClientThread;

    .line 887
    :cond_1
    iput-boolean v1, p0, Lcom/ext/networkplugin/NetworkManager;->m_is_server:Z

    .line 888
    iput-boolean v1, p0, Lcom/ext/networkplugin/NetworkManager;->m_is_client:Z

    .line 890
    iget-object v0, p0, Lcom/ext/networkplugin/NetworkManager;->mBluetoothReceiver:Lcom/ext/networkplugin/BluetoothReceiver;

    if-eqz v0, :cond_2

    .line 892
    iget-object v0, p0, Lcom/ext/networkplugin/NetworkManager;->mBluetoothReceiver:Lcom/ext/networkplugin/BluetoothReceiver;

    invoke-virtual {v0}, Lcom/ext/networkplugin/BluetoothReceiver;->Cleanup()V

    .line 895
    :cond_2
    return-void
.end method

.method public DiscoverDevices()V
    .locals 3

    .prologue
    .line 595
    iget-object v0, p0, Lcom/ext/networkplugin/NetworkManager;->mBluetoothReceiver:Lcom/ext/networkplugin/BluetoothReceiver;

    if-nez v0, :cond_0

    .line 596
    new-instance v0, Lcom/ext/networkplugin/BluetoothReceiver;

    invoke-direct {v0}, Lcom/ext/networkplugin/BluetoothReceiver;-><init>()V

    iput-object v0, p0, Lcom/ext/networkplugin/NetworkManager;->mBluetoothReceiver:Lcom/ext/networkplugin/BluetoothReceiver;

    .line 599
    :cond_0
    sget-object v0, Lcom/unity3d/player/UnityPlayer;->currentActivity:Landroid/app/Activity;

    .line 600
    new-instance v1, Landroid/content/IntentFilter;

    invoke-direct {v1}, Landroid/content/IntentFilter;-><init>()V

    .line 603
    const-string v2, "android.bluetooth.device.action.FOUND"

    invoke-virtual {v1, v2}, Landroid/content/IntentFilter;->addAction(Ljava/lang/String;)V

    .line 604
    const-string v2, "android.bluetooth.adapter.action.DISCOVERY_FINISHED"

    invoke-virtual {v1, v2}, Landroid/content/IntentFilter;->addAction(Ljava/lang/String;)V

    .line 606
    iget-object v2, p0, Lcom/ext/networkplugin/NetworkManager;->mBluetoothReceiver:Lcom/ext/networkplugin/BluetoothReceiver;

    invoke-virtual {v0, v2, v1}, Landroid/app/Activity;->registerReceiver(Landroid/content/BroadcastReceiver;Landroid/content/IntentFilter;)Landroid/content/Intent;

    .line 607
    iget-object v0, p0, Lcom/ext/networkplugin/NetworkManager;->mBluetoothAdapter:Landroid/bluetooth/BluetoothAdapter;

    invoke-virtual {v0}, Landroid/bluetooth/BluetoothAdapter;->startDiscovery()Z

    .line 608
    return-void
.end method

.method public EnableBluetoothAdapter()Z
    .locals 5

    .prologue
    const/4 v0, 0x0

    const/4 v1, 0x1

    .line 548
    iget-object v2, p0, Lcom/ext/networkplugin/NetworkManager;->mBluetoothAdapter:Landroid/bluetooth/BluetoothAdapter;

    if-nez v2, :cond_0

    .line 573
    :goto_0
    return v0

    .line 553
    :cond_0
    iget-object v2, p0, Lcom/ext/networkplugin/NetworkManager;->mBluetoothAdapter:Landroid/bluetooth/BluetoothAdapter;

    invoke-virtual {v2}, Landroid/bluetooth/BluetoothAdapter;->isEnabled()Z

    move-result v2

    if-nez v2, :cond_1

    .line 556
    new-instance v2, Landroid/content/Intent;

    const-string v3, "android.bluetooth.adapter.action.REQUEST_ENABLE"

    invoke-direct {v2, v3}, Landroid/content/Intent;-><init>(Ljava/lang/String;)V

    .line 557
    sget-object v3, Lcom/unity3d/player/UnityPlayer;->currentActivity:Landroid/app/Activity;

    .line 559
    invoke-virtual {v3, v2, v1}, Landroid/app/Activity;->startActivityForResult(Landroid/content/Intent;I)V

    .line 562
    :cond_1
    sget v2, Landroid/os/Build$VERSION;->SDK_INT:I

    const/16 v3, 0x17

    if-lt v2, v3, :cond_2

    .line 564
    sget-object v2, Lcom/unity3d/player/UnityPlayer;->currentActivity:Landroid/app/Activity;

    .line 565
    const-string v3, "android.permission.ACCESS_COARSE_LOCATION"

    invoke-virtual {v2, v3}, Landroid/app/Activity;->checkSelfPermission(Ljava/lang/String;)I

    move-result v3

    if-eqz v3, :cond_2

    .line 567
    new-array v3, v1, [Ljava/lang/String;

    const-string v4, "android.permission.ACCESS_COARSE_LOCATION"

    aput-object v4, v3, v0

    invoke-virtual {v2, v3, v1}, Landroid/app/Activity;->requestPermissions([Ljava/lang/String;I)V

    :cond_2
    move v0, v1

    .line 573
    goto :goto_0
.end method

.method EndDiscover()V
    .locals 1

    .prologue
    .line 612
    iget-object v0, p0, Lcom/ext/networkplugin/NetworkManager;->mBluetoothReceiver:Lcom/ext/networkplugin/BluetoothReceiver;

    if-nez v0, :cond_1

    .line 620
    :cond_0
    :goto_0
    return-void

    .line 616
    :cond_1
    iget-object v0, p0, Lcom/ext/networkplugin/NetworkManager;->mBluetoothAdapter:Landroid/bluetooth/BluetoothAdapter;

    invoke-virtual {v0}, Landroid/bluetooth/BluetoothAdapter;->isDiscovering()Z

    move-result v0

    if-eqz v0, :cond_0

    .line 618
    iget-object v0, p0, Lcom/ext/networkplugin/NetworkManager;->mBluetoothAdapter:Landroid/bluetooth/BluetoothAdapter;

    invoke-virtual {v0}, Landroid/bluetooth/BluetoothAdapter;->cancelDiscovery()Z

    goto :goto_0
.end method

.method public Finalize()V
    .locals 2

    .prologue
    const/4 v1, 0x0

    .line 904
    iget-object v0, p0, Lcom/ext/networkplugin/NetworkManager;->mServerThread:Lcom/ext/networkplugin/AcceptThread;

    if-eqz v0, :cond_0

    .line 906
    :try_start_0
    iget-object v0, p0, Lcom/ext/networkplugin/NetworkManager;->mServerThread:Lcom/ext/networkplugin/AcceptThread;

    invoke-virtual {v0}, Lcom/ext/networkplugin/AcceptThread;->join()V
    :try_end_0
    .catch Ljava/lang/InterruptedException; {:try_start_0 .. :try_end_0} :catch_0

    .line 911
    :goto_0
    iput-object v1, p0, Lcom/ext/networkplugin/NetworkManager;->mServerThread:Lcom/ext/networkplugin/AcceptThread;

    .line 914
    :cond_0
    iget-object v0, p0, Lcom/ext/networkplugin/NetworkManager;->mClientThread:Lcom/ext/networkplugin/ClientThread;

    if-eqz v0, :cond_1

    .line 916
    :try_start_1
    iget-object v0, p0, Lcom/ext/networkplugin/NetworkManager;->mClientThread:Lcom/ext/networkplugin/ClientThread;

    invoke-virtual {v0}, Lcom/ext/networkplugin/ClientThread;->join()V
    :try_end_1
    .catch Ljava/lang/InterruptedException; {:try_start_1 .. :try_end_1} :catch_1

    .line 921
    :goto_1
    iput-object v1, p0, Lcom/ext/networkplugin/NetworkManager;->mClientThread:Lcom/ext/networkplugin/ClientThread;

    .line 923
    :cond_1
    return-void

    .line 907
    :catch_0
    move-exception v0

    .line 909
    invoke-virtual {v0}, Ljava/lang/InterruptedException;->printStackTrace()V

    goto :goto_0

    .line 917
    :catch_1
    move-exception v0

    .line 919
    invoke-virtual {v0}, Ljava/lang/InterruptedException;->printStackTrace()V

    goto :goto_1
.end method

.method public GetBondedDevices()V
    .locals 3

    .prologue
    .line 642
    iget-object v0, p0, Lcom/ext/networkplugin/NetworkManager;->mBluetoothAdapter:Landroid/bluetooth/BluetoothAdapter;

    invoke-virtual {v0}, Landroid/bluetooth/BluetoothAdapter;->getBondedDevices()Ljava/util/Set;

    move-result-object v0

    .line 643
    invoke-interface {v0}, Ljava/util/Set;->iterator()Ljava/util/Iterator;

    move-result-object v1

    :goto_0
    invoke-interface {v1}, Ljava/util/Iterator;->hasNext()Z

    move-result v0

    if-eqz v0, :cond_0

    invoke-interface {v1}, Ljava/util/Iterator;->next()Ljava/lang/Object;

    move-result-object v0

    check-cast v0, Landroid/bluetooth/BluetoothDevice;

    .line 646
    iget-object v2, p0, Lcom/ext/networkplugin/NetworkManager;->mBluetoothReceiver:Lcom/ext/networkplugin/BluetoothReceiver;

    invoke-virtual {v2, v0}, Lcom/ext/networkplugin/BluetoothReceiver;->RegisterDevice(Landroid/bluetooth/BluetoothDevice;)V

    goto :goto_0

    .line 648
    :cond_0
    return-void
.end method

.method public GetDeviceName(I)Ljava/lang/String;
    .locals 1

    .prologue
    .line 636
    iget-object v0, p0, Lcom/ext/networkplugin/NetworkManager;->mBluetoothReceiver:Lcom/ext/networkplugin/BluetoothReceiver;

    if-nez v0, :cond_0

    .line 637
    const-string v0, "None Receiver"

    .line 638
    :goto_0
    return-object v0

    :cond_0
    iget-object v0, p0, Lcom/ext/networkplugin/NetworkManager;->mBluetoothReceiver:Lcom/ext/networkplugin/BluetoothReceiver;

    invoke-virtual {v0, p1}, Lcom/ext/networkplugin/BluetoothReceiver;->GetDeviceName(I)Ljava/lang/String;

    move-result-object v0

    goto :goto_0
.end method

.method public GetErrorCode()I
    .locals 3

    .prologue
    const/4 v1, -0x1

    .line 927
    .line 928
    iget-object v0, p0, Lcom/ext/networkplugin/NetworkManager;->mClientThread:Lcom/ext/networkplugin/ClientThread;

    if-eqz v0, :cond_0

    .line 930
    iget-object v0, p0, Lcom/ext/networkplugin/NetworkManager;->mClientThread:Lcom/ext/networkplugin/ClientThread;

    iget v0, v0, Lcom/ext/networkplugin/ClientThread;->errorCode:I

    if-eq v0, v1, :cond_0

    .line 932
    iget-object v0, p0, Lcom/ext/networkplugin/NetworkManager;->mClientThread:Lcom/ext/networkplugin/ClientThread;

    iget v0, v0, Lcom/ext/networkplugin/ClientThread;->errorCode:I

    .line 933
    iget-object v2, p0, Lcom/ext/networkplugin/NetworkManager;->mClientThread:Lcom/ext/networkplugin/ClientThread;

    iput v1, v2, Lcom/ext/networkplugin/ClientThread;->errorCode:I

    .line 944
    :goto_0
    return v0

    .line 938
    :cond_0
    iget v0, p0, Lcom/ext/networkplugin/NetworkManager;->errorCode:I

    if-eq v0, v1, :cond_1

    .line 940
    iget v0, p0, Lcom/ext/networkplugin/NetworkManager;->errorCode:I

    .line 941
    iput v1, p0, Lcom/ext/networkplugin/NetworkManager;->errorCode:I

    goto :goto_0

    :cond_1
    move v0, v1

    goto :goto_0
.end method

.method public GetFoundedDeviceNum()I
    .locals 1

    .prologue
    .line 630
    iget-object v0, p0, Lcom/ext/networkplugin/NetworkManager;->mBluetoothReceiver:Lcom/ext/networkplugin/BluetoothReceiver;

    if-nez v0, :cond_0

    .line 631
    const/4 v0, 0x0

    .line 632
    :goto_0
    return v0

    :cond_0
    iget-object v0, p0, Lcom/ext/networkplugin/NetworkManager;->mBluetoothReceiver:Lcom/ext/networkplugin/BluetoothReceiver;

    invoke-virtual {v0}, Lcom/ext/networkplugin/BluetoothReceiver;->GetFoundedDeviceNum()I

    move-result v0

    goto :goto_0
.end method

.method public GetFreeBuf()Lcom/ext/networkplugin/BufferWithSize;
    .locals 2

    .prologue
    .line 578
    iget-object v0, p0, Lcom/ext/networkplugin/NetworkManager;->m_free_buf:Ljava/util/concurrent/ConcurrentLinkedQueue;

    invoke-virtual {v0}, Ljava/util/concurrent/ConcurrentLinkedQueue;->poll()Ljava/lang/Object;

    move-result-object v0

    check-cast v0, Lcom/ext/networkplugin/BufferWithSize;

    .line 579
    if-nez v0, :cond_0

    .line 580
    new-instance v0, Lcom/ext/networkplugin/BufferWithSize;

    invoke-direct {v0}, Lcom/ext/networkplugin/BufferWithSize;-><init>()V

    .line 581
    :cond_0
    iget-object v1, v0, Lcom/ext/networkplugin/BufferWithSize;->data:[B

    array-length v1, v1

    iput v1, v0, Lcom/ext/networkplugin/BufferWithSize;->size:I

    .line 582
    return-object v0
.end method

.method public GetMessageToRecvTemp()I
    .locals 6

    .prologue
    const/4 v2, 0x0

    .line 840
    move v1, v2

    .line 842
    :goto_0
    iget-object v0, p0, Lcom/ext/networkplugin/NetworkManager;->m_recv_buf:Ljava/util/concurrent/ConcurrentLinkedDeque;

    invoke-virtual {v0}, Ljava/util/concurrent/ConcurrentLinkedDeque;->isEmpty()Z

    move-result v0

    if-nez v0, :cond_0

    .line 843
    iget-object v0, p0, Lcom/ext/networkplugin/NetworkManager;->m_recv_buf:Ljava/util/concurrent/ConcurrentLinkedDeque;

    invoke-virtual {v0}, Ljava/util/concurrent/ConcurrentLinkedDeque;->poll()Ljava/lang/Object;

    move-result-object v0

    check-cast v0, Lcom/ext/networkplugin/BufferWithSize;

    .line 844
    iget v3, v0, Lcom/ext/networkplugin/BufferWithSize;->size:I

    add-int/2addr v3, v1

    iget-object v4, p0, Lcom/ext/networkplugin/NetworkManager;->BufferForReceive:[B

    array-length v4, v4

    if-le v3, v4, :cond_1

    .line 845
    iget-object v2, p0, Lcom/ext/networkplugin/NetworkManager;->m_recv_buf:Ljava/util/concurrent/ConcurrentLinkedDeque;

    invoke-virtual {v2, v0}, Ljava/util/concurrent/ConcurrentLinkedDeque;->addFirst(Ljava/lang/Object;)V

    .line 853
    :cond_0
    return v1

    .line 849
    :cond_1
    iget-object v3, v0, Lcom/ext/networkplugin/BufferWithSize;->data:[B

    iget-object v4, p0, Lcom/ext/networkplugin/NetworkManager;->BufferForReceive:[B

    iget v5, v0, Lcom/ext/networkplugin/BufferWithSize;->size:I

    invoke-static {v3, v2, v4, v1, v5}, Ljava/lang/System;->arraycopy(Ljava/lang/Object;ILjava/lang/Object;II)V

    .line 850
    iget v3, v0, Lcom/ext/networkplugin/BufferWithSize;->size:I

    add-int/2addr v1, v3

    .line 851
    invoke-virtual {p0, v0}, Lcom/ext/networkplugin/NetworkManager;->PutFreeBuf(Lcom/ext/networkplugin/BufferWithSize;)V

    goto :goto_0
.end method

.method public GetOwnDeviceName()Ljava/lang/String;
    .locals 1

    .prologue
    .line 949
    sget-object v0, Landroid/os/Build;->MODEL:Ljava/lang/String;

    return-object v0
.end method

.method public GetSendQueueSize()I
    .locals 1

    .prologue
    .line 806
    iget-object v0, p0, Lcom/ext/networkplugin/NetworkManager;->mServerThread:Lcom/ext/networkplugin/AcceptThread;

    if-eqz v0, :cond_0

    .line 807
    iget-object v0, p0, Lcom/ext/networkplugin/NetworkManager;->mServerThread:Lcom/ext/networkplugin/AcceptThread;

    invoke-virtual {v0}, Lcom/ext/networkplugin/AcceptThread;->GetSendQueueSize()I

    move-result v0

    .line 812
    :goto_0
    return v0

    .line 808
    :cond_0
    iget-object v0, p0, Lcom/ext/networkplugin/NetworkManager;->mClientThread:Lcom/ext/networkplugin/ClientThread;

    if-eqz v0, :cond_1

    .line 809
    iget-object v0, p0, Lcom/ext/networkplugin/NetworkManager;->mClientThread:Lcom/ext/networkplugin/ClientThread;

    invoke-virtual {v0}, Lcom/ext/networkplugin/ClientThread;->GetSendQueueSize()I

    move-result v0

    goto :goto_0

    .line 812
    :cond_1
    const/4 v0, -0x1

    goto :goto_0
.end method

.method public HasReceiveData()Z
    .locals 1

    .prologue
    .line 816
    iget-object v0, p0, Lcom/ext/networkplugin/NetworkManager;->m_recv_buf:Ljava/util/concurrent/ConcurrentLinkedDeque;

    invoke-virtual {v0}, Ljava/util/concurrent/ConcurrentLinkedDeque;->isEmpty()Z

    move-result v0

    if-nez v0, :cond_0

    const/4 v0, 0x1

    :goto_0
    return v0

    :cond_0
    const/4 v0, 0x0

    goto :goto_0
.end method

.method public IsConnected()Z
    .locals 2

    .prologue
    .line 742
    const/4 v0, 0x0

    .line 743
    iget-boolean v1, p0, Lcom/ext/networkplugin/NetworkManager;->m_is_server:Z

    if-eqz v1, :cond_0

    iget-object v1, p0, Lcom/ext/networkplugin/NetworkManager;->mServerThread:Lcom/ext/networkplugin/AcceptThread;

    if-eqz v1, :cond_0

    .line 744
    iget-object v0, p0, Lcom/ext/networkplugin/NetworkManager;->mServerThread:Lcom/ext/networkplugin/AcceptThread;

    invoke-virtual {v0}, Lcom/ext/networkplugin/AcceptThread;->IsConnected()Z

    move-result v0

    .line 746
    :cond_0
    iget-boolean v1, p0, Lcom/ext/networkplugin/NetworkManager;->m_is_client:Z

    if-eqz v1, :cond_1

    iget-object v1, p0, Lcom/ext/networkplugin/NetworkManager;->mClientThread:Lcom/ext/networkplugin/ClientThread;

    if-eqz v1, :cond_1

    .line 747
    iget-object v0, p0, Lcom/ext/networkplugin/NetworkManager;->mClientThread:Lcom/ext/networkplugin/ClientThread;

    invoke-virtual {v0}, Lcom/ext/networkplugin/ClientThread;->IsConnected()Z

    move-result v0

    .line 750
    :cond_1
    return v0
.end method

.method public IsDiscovering()Z
    .locals 1

    .prologue
    .line 623
    iget-object v0, p0, Lcom/ext/networkplugin/NetworkManager;->mBluetoothReceiver:Lcom/ext/networkplugin/BluetoothReceiver;

    if-nez v0, :cond_0

    .line 624
    const/4 v0, 0x0

    .line 626
    :goto_0
    return v0

    :cond_0
    iget-object v0, p0, Lcom/ext/networkplugin/NetworkManager;->mBluetoothAdapter:Landroid/bluetooth/BluetoothAdapter;

    invoke-virtual {v0}, Landroid/bluetooth/BluetoothAdapter;->isDiscovering()Z

    move-result v0

    goto :goto_0
.end method

.method public IsEnableBluetoothAdapter()Z
    .locals 3

    .prologue
    const/4 v0, 0x0

    .line 525
    iget-object v1, p0, Lcom/ext/networkplugin/NetworkManager;->mBluetoothAdapter:Landroid/bluetooth/BluetoothAdapter;

    if-nez v1, :cond_1

    .line 543
    :cond_0
    :goto_0
    return v0

    .line 530
    :cond_1
    iget-object v1, p0, Lcom/ext/networkplugin/NetworkManager;->mBluetoothAdapter:Landroid/bluetooth/BluetoothAdapter;

    invoke-virtual {v1}, Landroid/bluetooth/BluetoothAdapter;->isEnabled()Z

    move-result v1

    if-eqz v1, :cond_0

    .line 534
    sget v1, Landroid/os/Build$VERSION;->SDK_INT:I

    const/16 v2, 0x17

    if-lt v1, v2, :cond_2

    .line 536
    sget-object v1, Lcom/unity3d/player/UnityPlayer;->currentActivity:Landroid/app/Activity;

    .line 537
    const-string v2, "android.permission.ACCESS_COARSE_LOCATION"

    invoke-virtual {v1, v2}, Landroid/app/Activity;->checkSelfPermission(Ljava/lang/String;)I

    move-result v1

    if-nez v1, :cond_0

    .line 543
    :cond_2
    const/4 v0, 0x1

    goto :goto_0
.end method

.method public IsExistBluetoothAdapter()Z
    .locals 3

    .prologue
    const/4 v0, 0x0

    .line 515
    iget-object v1, p0, Lcom/ext/networkplugin/NetworkManager;->mBluetoothAdapter:Landroid/bluetooth/BluetoothAdapter;

    if-nez v1, :cond_1

    .line 520
    :cond_0
    :goto_0
    return v0

    .line 517
    :cond_1
    iget-object v1, p0, Lcom/ext/networkplugin/NetworkManager;->mBluetoothAdapter:Landroid/bluetooth/BluetoothAdapter;

    const/4 v2, 0x0

    invoke-virtual {v1, v2}, Ljava/lang/Object;->equals(Ljava/lang/Object;)Z

    move-result v1

    if-nez v1, :cond_0

    .line 518
    const/4 v0, 0x1

    goto :goto_0
.end method

.method public IsServerAuthCleared()Z
    .locals 2

    .prologue
    .line 652
    iget-object v0, p0, Lcom/ext/networkplugin/NetworkManager;->mBluetoothAdapter:Landroid/bluetooth/BluetoothAdapter;

    invoke-virtual {v0}, Landroid/bluetooth/BluetoothAdapter;->getScanMode()I

    move-result v0

    const/16 v1, 0x17

    if-ne v0, v1, :cond_0

    const/4 v0, 0x1

    :goto_0
    return v0

    :cond_0
    const/4 v0, 0x0

    goto :goto_0
.end method

.method public Log(Ljava/lang/String;)V
    .locals 0

    .prologue
    .line 955
    return-void
.end method

.method public PutFreeBuf(Lcom/ext/networkplugin/BufferWithSize;)V
    .locals 1

    .prologue
    .line 587
    iget-object v0, p0, Lcom/ext/networkplugin/NetworkManager;->m_free_buf:Ljava/util/concurrent/ConcurrentLinkedQueue;

    invoke-virtual {v0, p1}, Ljava/util/concurrent/ConcurrentLinkedQueue;->add(Ljava/lang/Object;)Z

    .line 588
    return-void
.end method

.method public Search()V
    .locals 0

    .prologue
    .line 510
    invoke-virtual {p0}, Lcom/ext/networkplugin/NetworkManager;->DiscoverDevices()V

    .line 512
    return-void
.end method

.method public SendMessageFromSendTemp(I)V
    .locals 4

    .prologue
    const/4 v3, 0x0

    .line 786
    invoke-virtual {p0}, Lcom/ext/networkplugin/NetworkManager;->GetFreeBuf()Lcom/ext/networkplugin/BufferWithSize;

    move-result-object v0

    .line 787
    iget-object v1, v0, Lcom/ext/networkplugin/BufferWithSize;->data:[B

    array-length v1, v1

    if-le p1, v1, :cond_0

    .line 788
    iget-object v1, v0, Lcom/ext/networkplugin/BufferWithSize;->data:[B

    array-length p1, v1

    .line 789
    :cond_0
    iget-object v1, p0, Lcom/ext/networkplugin/NetworkManager;->BufferForSend:[B

    iget-object v2, v0, Lcom/ext/networkplugin/BufferWithSize;->data:[B

    invoke-static {v1, v3, v2, v3, p1}, Ljava/lang/System;->arraycopy(Ljava/lang/Object;ILjava/lang/Object;II)V

    .line 790
    iput p1, v0, Lcom/ext/networkplugin/BufferWithSize;->size:I

    .line 792
    iget-boolean v1, p0, Lcom/ext/networkplugin/NetworkManager;->m_is_server:Z

    if-eqz v1, :cond_2

    .line 794
    :try_start_0
    iget-object v1, p0, Lcom/ext/networkplugin/NetworkManager;->mServerThread:Lcom/ext/networkplugin/AcceptThread;

    invoke-virtual {v1, v0}, Lcom/ext/networkplugin/AcceptThread;->sendMessage(Lcom/ext/networkplugin/BufferWithSize;)V
    :try_end_0
    .catch Ljava/io/IOException; {:try_start_0 .. :try_end_0} :catch_1

    .line 803
    :cond_1
    :goto_0
    return-void

    .line 797
    :cond_2
    iget-boolean v1, p0, Lcom/ext/networkplugin/NetworkManager;->m_is_client:Z

    if-eqz v1, :cond_1

    .line 799
    :try_start_1
    iget-object v1, p0, Lcom/ext/networkplugin/NetworkManager;->mClientThread:Lcom/ext/networkplugin/ClientThread;

    invoke-virtual {v1, v0}, Lcom/ext/networkplugin/ClientThread;->sendMessage(Lcom/ext/networkplugin/BufferWithSize;)V
    :try_end_1
    .catch Ljava/io/IOException; {:try_start_1 .. :try_end_1} :catch_0

    goto :goto_0

    .line 800
    :catch_0
    move-exception v0

    goto :goto_0

    .line 795
    :catch_1
    move-exception v0

    goto :goto_0
.end method

.method public StartClient()V
    .locals 1

    .prologue
    .line 701
    invoke-virtual {p0}, Lcom/ext/networkplugin/NetworkManager;->StartLocalVS()V

    .line 704
    iget-object v0, p0, Lcom/ext/networkplugin/NetworkManager;->mServerThread:Lcom/ext/networkplugin/AcceptThread;

    if-nez v0, :cond_0

    .line 706
    const/4 v0, 0x0

    iput-boolean v0, p0, Lcom/ext/networkplugin/NetworkManager;->m_is_server:Z

    .line 707
    const/4 v0, 0x1

    iput-boolean v0, p0, Lcom/ext/networkplugin/NetworkManager;->m_is_client:Z

    .line 709
    :cond_0
    invoke-virtual {p0}, Lcom/ext/networkplugin/NetworkManager;->DiscoverDevices()V

    .line 710
    return-void
.end method

.method StartLocalVS()V
    .locals 5

    .prologue
    const/4 v4, 0x1

    .line 678
    iget-object v0, p0, Lcom/ext/networkplugin/NetworkManager;->mBluetoothAdapter:Landroid/bluetooth/BluetoothAdapter;

    invoke-virtual {v0}, Landroid/bluetooth/BluetoothAdapter;->isEnabled()Z

    move-result v0

    if-nez v0, :cond_0

    .line 681
    new-instance v0, Landroid/content/Intent;

    const-string v1, "android.bluetooth.adapter.action.REQUEST_ENABLE"

    invoke-direct {v0, v1}, Landroid/content/Intent;-><init>(Ljava/lang/String;)V

    .line 682
    sget-object v1, Lcom/unity3d/player/UnityPlayer;->currentActivity:Landroid/app/Activity;

    .line 684
    invoke-virtual {v1, v0, v4}, Landroid/app/Activity;->startActivityForResult(Landroid/content/Intent;I)V

    .line 687
    :cond_0
    sget v0, Landroid/os/Build$VERSION;->SDK_INT:I

    const/16 v1, 0x17

    if-lt v0, v1, :cond_1

    .line 689
    sget-object v0, Lcom/unity3d/player/UnityPlayer;->currentActivity:Landroid/app/Activity;

    .line 691
    const-string v1, "android.permission.ACCESS_COARSE_LOCATION"

    invoke-virtual {v0, v1}, Landroid/app/Activity;->checkSelfPermission(Ljava/lang/String;)I

    move-result v1

    if-eqz v1, :cond_1

    .line 693
    new-array v1, v4, [Ljava/lang/String;

    const/4 v2, 0x0

    const-string v3, "android.permission.ACCESS_COARSE_LOCATION"

    aput-object v3, v1, v2

    invoke-virtual {v0, v1, v4}, Landroid/app/Activity;->requestPermissions([Ljava/lang/String;I)V

    .line 697
    :cond_1
    return-void
.end method

.method public StartServer()V
    .locals 3

    .prologue
    .line 656
    invoke-virtual {p0}, Lcom/ext/networkplugin/NetworkManager;->StartLocalVS()V

    .line 657
    const-string v0, "FIGHT"

    const-string v1, "DDD_HOGEHOGE"

    invoke-static {v0, v1}, Landroid/util/Log;->d(Ljava/lang/String;Ljava/lang/String;)I

    .line 658
    iget-object v0, p0, Lcom/ext/networkplugin/NetworkManager;->mBluetoothAdapter:Landroid/bluetooth/BluetoothAdapter;

    invoke-virtual {v0}, Landroid/bluetooth/BluetoothAdapter;->getScanMode()I

    move-result v0

    const/16 v1, 0x17

    if-eq v0, v1, :cond_0

    .line 659
    new-instance v0, Landroid/content/Intent;

    const-string v1, "android.bluetooth.adapter.action.REQUEST_DISCOVERABLE"

    invoke-direct {v0, v1}, Landroid/content/Intent;-><init>(Ljava/lang/String;)V

    iput-object v0, p0, Lcom/ext/networkplugin/NetworkManager;->discoverableIntent:Landroid/content/Intent;

    .line 660
    iget-object v0, p0, Lcom/ext/networkplugin/NetworkManager;->discoverableIntent:Landroid/content/Intent;

    const-string v1, "android.bluetooth.adapter.extra.DISCOVERABLE_DURATION"

    const/16 v2, 0x12c

    invoke-virtual {v0, v1, v2}, Landroid/content/Intent;->putExtra(Ljava/lang/String;I)Landroid/content/Intent;

    .line 661
    sget-object v0, Lcom/unity3d/player/UnityPlayer;->currentActivity:Landroid/app/Activity;

    .line 663
    iget-object v1, p0, Lcom/ext/networkplugin/NetworkManager;->discoverableIntent:Landroid/content/Intent;

    invoke-virtual {v0, v1}, Landroid/app/Activity;->startActivity(Landroid/content/Intent;)V

    .line 667
    :cond_0
    iget-object v0, p0, Lcom/ext/networkplugin/NetworkManager;->mServerThread:Lcom/ext/networkplugin/AcceptThread;

    if-eqz v0, :cond_1

    .line 668
    iget-object v0, p0, Lcom/ext/networkplugin/NetworkManager;->mServerThread:Lcom/ext/networkplugin/AcceptThread;

    invoke-virtual {v0}, Lcom/ext/networkplugin/AcceptThread;->cancel()V

    .line 670
    :cond_1
    new-instance v0, Lcom/ext/networkplugin/AcceptThread;

    iget-object v1, p0, Lcom/ext/networkplugin/NetworkManager;->mBluetoothAdapter:Landroid/bluetooth/BluetoothAdapter;

    invoke-direct {v0, v1, p0}, Lcom/ext/networkplugin/AcceptThread;-><init>(Landroid/bluetooth/BluetoothAdapter;Lcom/ext/networkplugin/NetworkManager;)V

    iput-object v0, p0, Lcom/ext/networkplugin/NetworkManager;->mServerThread:Lcom/ext/networkplugin/AcceptThread;

    .line 671
    iget-object v0, p0, Lcom/ext/networkplugin/NetworkManager;->mServerThread:Lcom/ext/networkplugin/AcceptThread;

    invoke-virtual {v0}, Lcom/ext/networkplugin/AcceptThread;->start()V

    .line 672
    const/4 v0, 0x0

    iput-boolean v0, p0, Lcom/ext/networkplugin/NetworkManager;->m_is_client:Z

    .line 673
    const/4 v0, 0x1

    iput-boolean v0, p0, Lcom/ext/networkplugin/NetworkManager;->m_is_server:Z

    .line 674
    return-void
.end method

.method public connect(I)V
    .locals 3

    .prologue
    .line 717
    iget-object v0, p0, Lcom/ext/networkplugin/NetworkManager;->mBluetoothReceiver:Lcom/ext/networkplugin/BluetoothReceiver;

    invoke-virtual {v0, p1}, Lcom/ext/networkplugin/BluetoothReceiver;->GetAddress(I)Ljava/lang/String;

    move-result-object v0

    .line 719
    const-string v1, ""

    if-ne v0, v1, :cond_0

    .line 739
    :goto_0
    return-void

    .line 724
    :cond_0
    iget-object v1, p0, Lcom/ext/networkplugin/NetworkManager;->mServerThread:Lcom/ext/networkplugin/AcceptThread;

    if-eqz v1, :cond_1

    .line 725
    iget-object v1, p0, Lcom/ext/networkplugin/NetworkManager;->mServerThread:Lcom/ext/networkplugin/AcceptThread;

    invoke-virtual {v1}, Lcom/ext/networkplugin/AcceptThread;->cancel()V

    .line 727
    :try_start_0
    iget-object v1, p0, Lcom/ext/networkplugin/NetworkManager;->mServerThread:Lcom/ext/networkplugin/AcceptThread;

    invoke-virtual {v1}, Lcom/ext/networkplugin/AcceptThread;->join()V
    :try_end_0
    .catch Ljava/lang/Exception; {:try_start_0 .. :try_end_0} :catch_0

    .line 730
    :goto_1
    const/4 v1, 0x0

    iput-object v1, p0, Lcom/ext/networkplugin/NetworkManager;->mServerThread:Lcom/ext/networkplugin/AcceptThread;

    .line 734
    :cond_1
    new-instance v1, Lcom/ext/networkplugin/ClientThread;

    iget-object v2, p0, Lcom/ext/networkplugin/NetworkManager;->mBluetoothAdapter:Landroid/bluetooth/BluetoothAdapter;

    invoke-direct {v1, v0, v2, p0}, Lcom/ext/networkplugin/ClientThread;-><init>(Ljava/lang/String;Landroid/bluetooth/BluetoothAdapter;Lcom/ext/networkplugin/NetworkManager;)V

    iput-object v1, p0, Lcom/ext/networkplugin/NetworkManager;->mClientThread:Lcom/ext/networkplugin/ClientThread;

    .line 735
    iget-object v0, p0, Lcom/ext/networkplugin/NetworkManager;->mClientThread:Lcom/ext/networkplugin/ClientThread;

    invoke-virtual {v0}, Lcom/ext/networkplugin/ClientThread;->start()V

    .line 737
    const/4 v0, 0x0

    iput-boolean v0, p0, Lcom/ext/networkplugin/NetworkManager;->m_is_server:Z

    .line 738
    const/4 v0, 0x1

    iput-boolean v0, p0, Lcom/ext/networkplugin/NetworkManager;->m_is_client:Z

    goto :goto_0

    .line 728
    :catch_0
    move-exception v1

    goto :goto_1
.end method
