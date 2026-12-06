.class Lcom/ext/networkplugin/SendThread;
.super Ljava/lang/Thread;
.source "NetworkManager.java"


# instance fields
.field protected mManager:Lcom/ext/networkplugin/NetworkManager;

.field protected mSocket:Landroid/bluetooth/BluetoothSocket;

.field private final m_poison_object:Lcom/ext/networkplugin/BufferWithSize;

.field protected m_send_queue:Ljava/util/concurrent/BlockingQueue;
    .annotation system Ldalvik/annotation/Signature;
        value = {
            "Ljava/util/concurrent/BlockingQueue",
            "<",
            "Lcom/ext/networkplugin/BufferWithSize;",
            ">;"
        }
    .end annotation
.end field


# direct methods
.method public constructor <init>(Landroid/bluetooth/BluetoothSocket;Lcom/ext/networkplugin/NetworkManager;)V
    .locals 1

    .prologue
    .line 203
    invoke-direct {p0}, Ljava/lang/Thread;-><init>()V

    .line 204
    iput-object p1, p0, Lcom/ext/networkplugin/SendThread;->mSocket:Landroid/bluetooth/BluetoothSocket;

    .line 205
    iput-object p2, p0, Lcom/ext/networkplugin/SendThread;->mManager:Lcom/ext/networkplugin/NetworkManager;

    .line 207
    new-instance v0, Ljava/util/concurrent/LinkedBlockingQueue;

    invoke-direct {v0}, Ljava/util/concurrent/LinkedBlockingQueue;-><init>()V

    iput-object v0, p0, Lcom/ext/networkplugin/SendThread;->m_send_queue:Ljava/util/concurrent/BlockingQueue;

    .line 208
    iget-object v0, p0, Lcom/ext/networkplugin/SendThread;->m_send_queue:Ljava/util/concurrent/BlockingQueue;

    invoke-interface {v0}, Ljava/util/concurrent/BlockingQueue;->clear()V

    .line 211
    new-instance v0, Lcom/ext/networkplugin/BufferWithSize;

    invoke-direct {v0}, Lcom/ext/networkplugin/BufferWithSize;-><init>()V

    iput-object v0, p0, Lcom/ext/networkplugin/SendThread;->m_poison_object:Lcom/ext/networkplugin/BufferWithSize;

    .line 212
    return-void
.end method


# virtual methods
.method public AddData(Lcom/ext/networkplugin/BufferWithSize;)V
    .locals 1

    .prologue
    .line 262
    :try_start_0
    iget-object v0, p0, Lcom/ext/networkplugin/SendThread;->m_send_queue:Ljava/util/concurrent/BlockingQueue;

    invoke-interface {v0, p1}, Ljava/util/concurrent/BlockingQueue;->put(Ljava/lang/Object;)V
    :try_end_0
    .catch Ljava/lang/InterruptedException; {:try_start_0 .. :try_end_0} :catch_0

    .line 267
    :goto_0
    return-void

    .line 263
    :catch_0
    move-exception v0

    .line 265
    invoke-virtual {v0}, Ljava/lang/InterruptedException;->printStackTrace()V

    goto :goto_0
.end method

.method public GetSendQueueSize()I
    .locals 1

    .prologue
    .line 274
    iget-object v0, p0, Lcom/ext/networkplugin/SendThread;->m_send_queue:Ljava/util/concurrent/BlockingQueue;

    if-nez v0, :cond_0

    .line 275
    const/4 v0, -0x1

    .line 276
    :goto_0
    return v0

    :cond_0
    iget-object v0, p0, Lcom/ext/networkplugin/SendThread;->m_send_queue:Ljava/util/concurrent/BlockingQueue;

    invoke-interface {v0}, Ljava/util/concurrent/BlockingQueue;->size()I

    move-result v0

    goto :goto_0
.end method

.method public IsConnected()Z
    .locals 1

    .prologue
    .line 270
    iget-object v0, p0, Lcom/ext/networkplugin/SendThread;->mSocket:Landroid/bluetooth/BluetoothSocket;

    if-eqz v0, :cond_0

    iget-object v0, p0, Lcom/ext/networkplugin/SendThread;->mSocket:Landroid/bluetooth/BluetoothSocket;

    invoke-virtual {v0}, Landroid/bluetooth/BluetoothSocket;->isConnected()Z

    move-result v0

    if-eqz v0, :cond_0

    const/4 v0, 0x1

    :goto_0
    return v0

    :cond_0
    const/4 v0, 0x0

    goto :goto_0
.end method

.method public cancel()V
    .locals 2

    .prologue
    .line 280
    iget-object v0, p0, Lcom/ext/networkplugin/SendThread;->m_send_queue:Ljava/util/concurrent/BlockingQueue;

    iget-object v1, p0, Lcom/ext/networkplugin/SendThread;->m_poison_object:Lcom/ext/networkplugin/BufferWithSize;

    invoke-interface {v0, v1}, Ljava/util/concurrent/BlockingQueue;->add(Ljava/lang/Object;)Z

    .line 281
    return-void
.end method

.method protected loop()V
    .locals 5
    .annotation system Ldalvik/annotation/Throws;
        value = {
            Ljava/io/IOException;
        }
    .end annotation

    .prologue
    .line 215
    iget-object v0, p0, Lcom/ext/networkplugin/SendThread;->mSocket:Landroid/bluetooth/BluetoothSocket;

    invoke-virtual {v0}, Landroid/bluetooth/BluetoothSocket;->getOutputStream()Ljava/io/OutputStream;

    move-result-object v1

    .line 220
    :goto_0
    :try_start_0
    iget-object v0, p0, Lcom/ext/networkplugin/SendThread;->m_send_queue:Ljava/util/concurrent/BlockingQueue;

    invoke-interface {v0}, Ljava/util/concurrent/BlockingQueue;->take()Ljava/lang/Object;

    move-result-object v0

    check-cast v0, Lcom/ext/networkplugin/BufferWithSize;

    .line 221
    if-eqz v0, :cond_0

    iget v2, v0, Lcom/ext/networkplugin/BufferWithSize;->size:I

    if-ltz v2, :cond_0

    iget-object v2, p0, Lcom/ext/networkplugin/SendThread;->m_poison_object:Lcom/ext/networkplugin/BufferWithSize;
    :try_end_0
    .catch Ljava/lang/Exception; {:try_start_0 .. :try_end_0} :catch_0

    if-ne v0, v2, :cond_1

    .line 237
    :cond_0
    :goto_1
    const/4 v0, 0x0

    iput-object v0, p0, Lcom/ext/networkplugin/SendThread;->mSocket:Landroid/bluetooth/BluetoothSocket;

    .line 238
    return-void

    .line 223
    :cond_1
    :try_start_1
    iget-object v2, v0, Lcom/ext/networkplugin/BufferWithSize;->data:[B

    const/4 v3, 0x0

    iget v4, v0, Lcom/ext/networkplugin/BufferWithSize;->size:I

    invoke-virtual {v1, v2, v3, v4}, Ljava/io/OutputStream;->write([BII)V

    .line 224
    iget-object v2, p0, Lcom/ext/networkplugin/SendThread;->m_send_queue:Ljava/util/concurrent/BlockingQueue;

    invoke-interface {v2}, Ljava/util/concurrent/BlockingQueue;->peek()Ljava/lang/Object;

    move-result-object v2

    if-nez v2, :cond_2

    .line 225
    invoke-virtual {v1}, Ljava/io/OutputStream;->flush()V

    .line 226
    :cond_2
    iget-object v2, p0, Lcom/ext/networkplugin/SendThread;->mManager:Lcom/ext/networkplugin/NetworkManager;

    invoke-virtual {v2, v0}, Lcom/ext/networkplugin/NetworkManager;->PutFreeBuf(Lcom/ext/networkplugin/BufferWithSize;)V
    :try_end_1
    .catch Ljava/lang/Exception; {:try_start_1 .. :try_end_1} :catch_0

    goto :goto_0

    .line 227
    :catch_0
    move-exception v0

    goto :goto_1
.end method

.method public run()V
    .locals 1

    .prologue
    .line 254
    :try_start_0
    invoke-virtual {p0}, Lcom/ext/networkplugin/SendThread;->loop()V
    :try_end_0
    .catch Ljava/io/IOException; {:try_start_0 .. :try_end_0} :catch_0

    .line 258
    :goto_0
    return-void

    .line 255
    :catch_0
    move-exception v0

    .line 256
    invoke-virtual {v0}, Ljava/io/IOException;->printStackTrace()V

    goto :goto_0
.end method
