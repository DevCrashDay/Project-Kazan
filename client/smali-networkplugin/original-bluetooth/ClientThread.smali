.class Lcom/ext/networkplugin/ClientThread;
.super Lcom/ext/networkplugin/ReceiverThread;
.source "NetworkManager.java"


# instance fields
.field FAIL_COUNT:I

.field public errorCode:I

.field private final mAdapter:Landroid/bluetooth/BluetoothAdapter;

.field private final mServer:Landroid/bluetooth/BluetoothDevice;


# direct methods
.method public constructor <init>(Ljava/lang/String;Landroid/bluetooth/BluetoothAdapter;Lcom/ext/networkplugin/NetworkManager;)V
    .locals 2

    .prologue
    .line 377
    invoke-direct {p0}, Lcom/ext/networkplugin/ReceiverThread;-><init>()V

    .line 374
    const/4 v0, -0x1

    iput v0, p0, Lcom/ext/networkplugin/ClientThread;->errorCode:I

    .line 389
    const/4 v0, 0x5

    iput v0, p0, Lcom/ext/networkplugin/ClientThread;->FAIL_COUNT:I

    .line 379
    iput-object p2, p0, Lcom/ext/networkplugin/ClientThread;->mAdapter:Landroid/bluetooth/BluetoothAdapter;

    .line 380
    iput-object p3, p0, Lcom/ext/networkplugin/ClientThread;->mManager:Lcom/ext/networkplugin/NetworkManager;

    .line 381
    iget-object v0, p0, Lcom/ext/networkplugin/ClientThread;->mAdapter:Landroid/bluetooth/BluetoothAdapter;

    invoke-virtual {v0, p1}, Landroid/bluetooth/BluetoothAdapter;->getRemoteDevice(Ljava/lang/String;)Landroid/bluetooth/BluetoothDevice;

    move-result-object v0

    iput-object v0, p0, Lcom/ext/networkplugin/ClientThread;->mServer:Landroid/bluetooth/BluetoothDevice;

    .line 383
    :try_start_0
    iget-object v0, p0, Lcom/ext/networkplugin/ClientThread;->mServer:Landroid/bluetooth/BluetoothDevice;

    sget-object v1, Lcom/ext/networkplugin/AcceptThread;->BNSFIGHT_UUID:Ljava/util/UUID;

    invoke-virtual {v0, v1}, Landroid/bluetooth/BluetoothDevice;->createRfcommSocketToServiceRecord(Ljava/util/UUID;)Landroid/bluetooth/BluetoothSocket;

    move-result-object v0

    iput-object v0, p0, Lcom/ext/networkplugin/ClientThread;->mSocket:Landroid/bluetooth/BluetoothSocket;
    :try_end_0
    .catch Ljava/io/IOException; {:try_start_0 .. :try_end_0} :catch_0

    .line 387
    :goto_0
    return-void

    .line 384
    :catch_0
    move-exception v0

    .line 385
    invoke-virtual {v0}, Ljava/io/IOException;->printStackTrace()V

    goto :goto_0
.end method


# virtual methods
.method public cancel()V
    .locals 1

    .prologue
    .line 449
    :try_start_0
    iget-object v0, p0, Lcom/ext/networkplugin/ClientThread;->m_send_thread:Lcom/ext/networkplugin/SendThread;

    if-eqz v0, :cond_0

    .line 451
    iget-object v0, p0, Lcom/ext/networkplugin/ClientThread;->m_send_thread:Lcom/ext/networkplugin/SendThread;

    invoke-virtual {v0}, Lcom/ext/networkplugin/SendThread;->cancel()V

    .line 454
    :cond_0
    iget-object v0, p0, Lcom/ext/networkplugin/ClientThread;->mSocket:Landroid/bluetooth/BluetoothSocket;

    if-eqz v0, :cond_1

    .line 456
    iget-object v0, p0, Lcom/ext/networkplugin/ClientThread;->mSocket:Landroid/bluetooth/BluetoothSocket;

    invoke-virtual {v0}, Landroid/bluetooth/BluetoothSocket;->close()V

    .line 457
    const/4 v0, 0x0

    iput-object v0, p0, Lcom/ext/networkplugin/ClientThread;->mSocket:Landroid/bluetooth/BluetoothSocket;
    :try_end_0
    .catch Ljava/io/IOException; {:try_start_0 .. :try_end_0} :catch_0

    .line 462
    :cond_1
    :goto_0
    return-void

    .line 459
    :catch_0
    move-exception v0

    .line 460
    invoke-virtual {v0}, Ljava/io/IOException;->printStackTrace()V

    goto :goto_0
.end method

.method public run()V
    .locals 6

    .prologue
    const/4 v2, 0x0

    .line 393
    iget-object v0, p0, Lcom/ext/networkplugin/ClientThread;->mAdapter:Landroid/bluetooth/BluetoothAdapter;

    invoke-virtual {v0}, Landroid/bluetooth/BluetoothAdapter;->cancelDiscovery()Z

    .line 397
    const/4 v0, 0x1

    move v1, v2

    .line 399
    :cond_0
    iget-object v3, p0, Lcom/ext/networkplugin/ClientThread;->mSocket:Landroid/bluetooth/BluetoothSocket;

    if-nez v3, :cond_2

    .line 445
    :cond_1
    :goto_0
    return-void

    .line 405
    :cond_2
    :try_start_0
    iget-object v3, p0, Lcom/ext/networkplugin/ClientThread;->mSocket:Landroid/bluetooth/BluetoothSocket;

    invoke-virtual {v3}, Landroid/bluetooth/BluetoothSocket;->connect()V
    :try_end_0
    .catch Ljava/io/IOException; {:try_start_0 .. :try_end_0} :catch_0

    move v0, v2

    .line 415
    :goto_1
    if-eqz v0, :cond_3

    iget v3, p0, Lcom/ext/networkplugin/ClientThread;->FAIL_COUNT:I

    if-ge v1, v3, :cond_3

    iget-object v3, p0, Lcom/ext/networkplugin/ClientThread;->mSocket:Landroid/bluetooth/BluetoothSocket;

    if-nez v3, :cond_0

    .line 419
    :cond_3
    if-eqz v0, :cond_4

    .line 421
    const/4 v0, 0x2

    iput v0, p0, Lcom/ext/networkplugin/ClientThread;->errorCode:I

    goto :goto_0

    .line 407
    :catch_0
    move-exception v3

    .line 410
    add-int/lit8 v1, v1, 0x1

    .line 411
    const-wide/16 v4, 0x3e8

    :try_start_1
    invoke-static {v4, v5}, Ljava/lang/Thread;->sleep(J)V
    :try_end_1
    .catch Ljava/lang/InterruptedException; {:try_start_1 .. :try_end_1} :catch_1

    goto :goto_1

    .line 412
    :catch_1
    move-exception v3

    goto :goto_1

    .line 427
    :cond_4
    :try_start_2
    new-instance v0, Lcom/ext/networkplugin/SendThread;

    iget-object v1, p0, Lcom/ext/networkplugin/ClientThread;->mSocket:Landroid/bluetooth/BluetoothSocket;

    iget-object v2, p0, Lcom/ext/networkplugin/ClientThread;->mManager:Lcom/ext/networkplugin/NetworkManager;

    invoke-direct {v0, v1, v2}, Lcom/ext/networkplugin/SendThread;-><init>(Landroid/bluetooth/BluetoothSocket;Lcom/ext/networkplugin/NetworkManager;)V

    iput-object v0, p0, Lcom/ext/networkplugin/ClientThread;->m_send_thread:Lcom/ext/networkplugin/SendThread;

    .line 428
    iget-object v0, p0, Lcom/ext/networkplugin/ClientThread;->m_send_thread:Lcom/ext/networkplugin/SendThread;

    invoke-virtual {v0}, Lcom/ext/networkplugin/SendThread;->start()V

    .line 430
    invoke-virtual {p0}, Lcom/ext/networkplugin/ClientThread;->loop()V
    :try_end_2
    .catch Ljava/io/IOException; {:try_start_2 .. :try_end_2} :catch_3
    .catchall {:try_start_2 .. :try_end_2} :catchall_0

    .line 436
    :try_start_3
    iget-object v0, p0, Lcom/ext/networkplugin/ClientThread;->m_send_thread:Lcom/ext/networkplugin/SendThread;

    if-eqz v0, :cond_1

    .line 437
    iget-object v0, p0, Lcom/ext/networkplugin/ClientThread;->m_send_thread:Lcom/ext/networkplugin/SendThread;

    invoke-virtual {v0}, Lcom/ext/networkplugin/SendThread;->join()V
    :try_end_3
    .catch Ljava/lang/InterruptedException; {:try_start_3 .. :try_end_3} :catch_2

    goto :goto_0

    .line 439
    :catch_2
    move-exception v0

    .line 441
    invoke-virtual {v0}, Ljava/lang/InterruptedException;->printStackTrace()V

    goto :goto_0

    .line 431
    :catch_3
    move-exception v0

    .line 432
    :try_start_4
    invoke-virtual {v0}, Ljava/io/IOException;->printStackTrace()V
    :try_end_4
    .catchall {:try_start_4 .. :try_end_4} :catchall_0

    .line 436
    :try_start_5
    iget-object v0, p0, Lcom/ext/networkplugin/ClientThread;->m_send_thread:Lcom/ext/networkplugin/SendThread;

    if-eqz v0, :cond_1

    .line 437
    iget-object v0, p0, Lcom/ext/networkplugin/ClientThread;->m_send_thread:Lcom/ext/networkplugin/SendThread;

    invoke-virtual {v0}, Lcom/ext/networkplugin/SendThread;->join()V
    :try_end_5
    .catch Ljava/lang/InterruptedException; {:try_start_5 .. :try_end_5} :catch_4

    goto :goto_0

    .line 439
    :catch_4
    move-exception v0

    .line 441
    invoke-virtual {v0}, Ljava/lang/InterruptedException;->printStackTrace()V

    goto :goto_0

    .line 434
    :catchall_0
    move-exception v0

    .line 436
    :try_start_6
    iget-object v1, p0, Lcom/ext/networkplugin/ClientThread;->m_send_thread:Lcom/ext/networkplugin/SendThread;

    if-eqz v1, :cond_5

    .line 437
    iget-object v1, p0, Lcom/ext/networkplugin/ClientThread;->m_send_thread:Lcom/ext/networkplugin/SendThread;

    invoke-virtual {v1}, Lcom/ext/networkplugin/SendThread;->join()V
    :try_end_6
    .catch Ljava/lang/InterruptedException; {:try_start_6 .. :try_end_6} :catch_5

    .line 442
    :cond_5
    :goto_2
    throw v0

    .line 439
    :catch_5
    move-exception v1

    .line 441
    invoke-virtual {v1}, Ljava/lang/InterruptedException;->printStackTrace()V

    goto :goto_2
.end method
