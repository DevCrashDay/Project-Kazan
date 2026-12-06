.class Lcom/ext/networkplugin/AcceptThread;
.super Lcom/ext/networkplugin/ReceiverThread;
.source "NetworkManager.java"


# static fields
.field public static final BNSFIGHT_UUID:Ljava/util/UUID;

.field public static final MY_APP:Ljava/lang/String; = "BNSFight.exe"


# instance fields
.field private final mAdapter:Landroid/bluetooth/BluetoothAdapter;

.field private mServerSocket:Landroid/bluetooth/BluetoothServerSocket;


# direct methods
.method static constructor <clinit>()V
    .locals 1

    .prologue
    .line 289
    const-string v0, "fd733338-68dc-11e6-8f79-f8b156e0d864"

    invoke-static {v0}, Ljava/util/UUID;->fromString(Ljava/lang/String;)Ljava/util/UUID;

    move-result-object v0

    sput-object v0, Lcom/ext/networkplugin/AcceptThread;->BNSFIGHT_UUID:Ljava/util/UUID;

    return-void
.end method

.method public constructor <init>(Landroid/bluetooth/BluetoothAdapter;Lcom/ext/networkplugin/NetworkManager;)V
    .locals 4

    .prologue
    const/4 v0, 0x0

    .line 291
    invoke-direct {p0}, Lcom/ext/networkplugin/ReceiverThread;-><init>()V

    .line 292
    iput-object p1, p0, Lcom/ext/networkplugin/AcceptThread;->mAdapter:Landroid/bluetooth/BluetoothAdapter;

    .line 293
    iput-object p2, p0, Lcom/ext/networkplugin/AcceptThread;->mManager:Lcom/ext/networkplugin/NetworkManager;

    .line 296
    iput-object v0, p0, Lcom/ext/networkplugin/AcceptThread;->mSocket:Landroid/bluetooth/BluetoothSocket;

    .line 297
    iput-object v0, p0, Lcom/ext/networkplugin/AcceptThread;->m_send_thread:Lcom/ext/networkplugin/SendThread;

    .line 300
    :try_start_0
    iget-object v1, p0, Lcom/ext/networkplugin/AcceptThread;->mAdapter:Landroid/bluetooth/BluetoothAdapter;

    const-string v2, "BNSFight.exe"

    sget-object v3, Lcom/ext/networkplugin/AcceptThread;->BNSFIGHT_UUID:Ljava/util/UUID;

    invoke-virtual {v1, v2, v3}, Landroid/bluetooth/BluetoothAdapter;->listenUsingRfcommWithServiceRecord(Ljava/lang/String;Ljava/util/UUID;)Landroid/bluetooth/BluetoothServerSocket;
    :try_end_0
    .catch Ljava/io/IOException; {:try_start_0 .. :try_end_0} :catch_0

    move-result-object v0

    .line 304
    :goto_0
    iput-object v0, p0, Lcom/ext/networkplugin/AcceptThread;->mServerSocket:Landroid/bluetooth/BluetoothServerSocket;

    .line 305
    return-void

    .line 301
    :catch_0
    move-exception v1

    .line 302
    invoke-virtual {v1}, Ljava/io/IOException;->printStackTrace()V

    goto :goto_0
.end method


# virtual methods
.method public cancel()V
    .locals 1

    .prologue
    .line 351
    :try_start_0
    iget-object v0, p0, Lcom/ext/networkplugin/AcceptThread;->m_send_thread:Lcom/ext/networkplugin/SendThread;

    if-eqz v0, :cond_0

    .line 352
    iget-object v0, p0, Lcom/ext/networkplugin/AcceptThread;->m_send_thread:Lcom/ext/networkplugin/SendThread;

    invoke-virtual {v0}, Lcom/ext/networkplugin/SendThread;->cancel()V

    .line 354
    :cond_0
    iget-object v0, p0, Lcom/ext/networkplugin/AcceptThread;->mSocket:Landroid/bluetooth/BluetoothSocket;

    if-eqz v0, :cond_1

    .line 355
    iget-object v0, p0, Lcom/ext/networkplugin/AcceptThread;->mSocket:Landroid/bluetooth/BluetoothSocket;

    invoke-virtual {v0}, Landroid/bluetooth/BluetoothSocket;->close()V

    .line 356
    const/4 v0, 0x0

    iput-object v0, p0, Lcom/ext/networkplugin/AcceptThread;->mSocket:Landroid/bluetooth/BluetoothSocket;

    .line 358
    :cond_1
    iget-object v0, p0, Lcom/ext/networkplugin/AcceptThread;->mServerSocket:Landroid/bluetooth/BluetoothServerSocket;

    if-eqz v0, :cond_2

    .line 360
    iget-object v0, p0, Lcom/ext/networkplugin/AcceptThread;->mAdapter:Landroid/bluetooth/BluetoothAdapter;

    invoke-virtual {v0}, Landroid/bluetooth/BluetoothAdapter;->cancelDiscovery()Z

    .line 361
    iget-object v0, p0, Lcom/ext/networkplugin/AcceptThread;->mServerSocket:Landroid/bluetooth/BluetoothServerSocket;

    invoke-virtual {v0}, Landroid/bluetooth/BluetoothServerSocket;->close()V

    .line 362
    const/4 v0, 0x0

    iput-object v0, p0, Lcom/ext/networkplugin/AcceptThread;->mServerSocket:Landroid/bluetooth/BluetoothServerSocket;
    :try_end_0
    .catch Ljava/io/IOException; {:try_start_0 .. :try_end_0} :catch_0

    .line 367
    :cond_2
    :goto_0
    return-void

    .line 364
    :catch_0
    move-exception v0

    .line 365
    invoke-virtual {v0}, Ljava/io/IOException;->printStackTrace()V

    goto :goto_0
.end method

.method public run()V
    .locals 3

    .prologue
    .line 320
    :try_start_0
    iget-object v0, p0, Lcom/ext/networkplugin/AcceptThread;->mServerSocket:Landroid/bluetooth/BluetoothServerSocket;

    invoke-virtual {v0}, Landroid/bluetooth/BluetoothServerSocket;->accept()Landroid/bluetooth/BluetoothSocket;

    move-result-object v0

    iput-object v0, p0, Lcom/ext/networkplugin/AcceptThread;->mSocket:Landroid/bluetooth/BluetoothSocket;

    .line 323
    iget-object v0, p0, Lcom/ext/networkplugin/AcceptThread;->mAdapter:Landroid/bluetooth/BluetoothAdapter;

    invoke-virtual {v0}, Landroid/bluetooth/BluetoothAdapter;->cancelDiscovery()Z

    .line 326
    iget-object v0, p0, Lcom/ext/networkplugin/AcceptThread;->mServerSocket:Landroid/bluetooth/BluetoothServerSocket;

    invoke-virtual {v0}, Landroid/bluetooth/BluetoothServerSocket;->close()V

    .line 327
    const/4 v0, 0x0

    iput-object v0, p0, Lcom/ext/networkplugin/AcceptThread;->mServerSocket:Landroid/bluetooth/BluetoothServerSocket;

    .line 330
    new-instance v0, Lcom/ext/networkplugin/SendThread;

    iget-object v1, p0, Lcom/ext/networkplugin/AcceptThread;->mSocket:Landroid/bluetooth/BluetoothSocket;

    iget-object v2, p0, Lcom/ext/networkplugin/AcceptThread;->mManager:Lcom/ext/networkplugin/NetworkManager;

    invoke-direct {v0, v1, v2}, Lcom/ext/networkplugin/SendThread;-><init>(Landroid/bluetooth/BluetoothSocket;Lcom/ext/networkplugin/NetworkManager;)V

    iput-object v0, p0, Lcom/ext/networkplugin/AcceptThread;->m_send_thread:Lcom/ext/networkplugin/SendThread;

    .line 331
    iget-object v0, p0, Lcom/ext/networkplugin/AcceptThread;->m_send_thread:Lcom/ext/networkplugin/SendThread;

    invoke-virtual {v0}, Lcom/ext/networkplugin/SendThread;->start()V

    .line 333
    invoke-virtual {p0}, Lcom/ext/networkplugin/AcceptThread;->loop()V
    :try_end_0
    .catch Ljava/io/IOException; {:try_start_0 .. :try_end_0} :catch_1
    .catchall {:try_start_0 .. :try_end_0} :catchall_0

    .line 338
    :try_start_1
    iget-object v0, p0, Lcom/ext/networkplugin/AcceptThread;->m_send_thread:Lcom/ext/networkplugin/SendThread;

    if-eqz v0, :cond_0

    .line 339
    iget-object v0, p0, Lcom/ext/networkplugin/AcceptThread;->m_send_thread:Lcom/ext/networkplugin/SendThread;

    invoke-virtual {v0}, Lcom/ext/networkplugin/SendThread;->join()V
    :try_end_1
    .catch Ljava/lang/InterruptedException; {:try_start_1 .. :try_end_1} :catch_0

    .line 346
    :cond_0
    :goto_0
    return-void

    .line 341
    :catch_0
    move-exception v0

    .line 343
    invoke-virtual {v0}, Ljava/lang/InterruptedException;->printStackTrace()V

    goto :goto_0

    .line 334
    :catch_1
    move-exception v0

    .line 338
    :try_start_2
    iget-object v0, p0, Lcom/ext/networkplugin/AcceptThread;->m_send_thread:Lcom/ext/networkplugin/SendThread;

    if-eqz v0, :cond_0

    .line 339
    iget-object v0, p0, Lcom/ext/networkplugin/AcceptThread;->m_send_thread:Lcom/ext/networkplugin/SendThread;

    invoke-virtual {v0}, Lcom/ext/networkplugin/SendThread;->join()V
    :try_end_2
    .catch Ljava/lang/InterruptedException; {:try_start_2 .. :try_end_2} :catch_2

    goto :goto_0

    .line 341
    :catch_2
    move-exception v0

    .line 343
    invoke-virtual {v0}, Ljava/lang/InterruptedException;->printStackTrace()V

    goto :goto_0

    .line 337
    :catchall_0
    move-exception v0

    .line 338
    :try_start_3
    iget-object v1, p0, Lcom/ext/networkplugin/AcceptThread;->m_send_thread:Lcom/ext/networkplugin/SendThread;

    if-eqz v1, :cond_1

    .line 339
    iget-object v1, p0, Lcom/ext/networkplugin/AcceptThread;->m_send_thread:Lcom/ext/networkplugin/SendThread;

    invoke-virtual {v1}, Lcom/ext/networkplugin/SendThread;->join()V
    :try_end_3
    .catch Ljava/lang/InterruptedException; {:try_start_3 .. :try_end_3} :catch_3

    .line 344
    :cond_1
    :goto_1
    throw v0

    .line 341
    :catch_3
    move-exception v1

    .line 343
    invoke-virtual {v1}, Ljava/lang/InterruptedException;->printStackTrace()V

    goto :goto_1
.end method
