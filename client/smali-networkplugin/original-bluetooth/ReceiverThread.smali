.class abstract Lcom/ext/networkplugin/ReceiverThread;
.super Ljava/lang/Thread;
.source "NetworkManager.java"


# instance fields
.field protected mManager:Lcom/ext/networkplugin/NetworkManager;

.field protected mSocket:Landroid/bluetooth/BluetoothSocket;

.field protected m_send_thread:Lcom/ext/networkplugin/SendThread;


# direct methods
.method public constructor <init>()V
    .locals 1

    .prologue
    .line 146
    invoke-direct {p0}, Ljava/lang/Thread;-><init>()V

    .line 147
    const/4 v0, 0x0

    iput-object v0, p0, Lcom/ext/networkplugin/ReceiverThread;->m_send_thread:Lcom/ext/networkplugin/SendThread;

    .line 148
    return-void
.end method


# virtual methods
.method public GetSendQueueSize()I
    .locals 1

    .prologue
    .line 189
    iget-object v0, p0, Lcom/ext/networkplugin/ReceiverThread;->m_send_thread:Lcom/ext/networkplugin/SendThread;

    if-nez v0, :cond_0

    .line 190
    const/4 v0, -0x1

    .line 191
    :goto_0
    return v0

    :cond_0
    iget-object v0, p0, Lcom/ext/networkplugin/ReceiverThread;->m_send_thread:Lcom/ext/networkplugin/SendThread;

    invoke-virtual {v0}, Lcom/ext/networkplugin/SendThread;->GetSendQueueSize()I

    move-result v0

    goto :goto_0
.end method

.method protected IsConnected()Z
    .locals 1

    .prologue
    .line 181
    iget-object v0, p0, Lcom/ext/networkplugin/ReceiverThread;->m_send_thread:Lcom/ext/networkplugin/SendThread;

    if-eqz v0, :cond_0

    iget-object v0, p0, Lcom/ext/networkplugin/ReceiverThread;->mSocket:Landroid/bluetooth/BluetoothSocket;

    if-nez v0, :cond_1

    .line 182
    :cond_0
    const/4 v0, 0x0

    .line 185
    :goto_0
    return v0

    :cond_1
    iget-object v0, p0, Lcom/ext/networkplugin/ReceiverThread;->m_send_thread:Lcom/ext/networkplugin/SendThread;

    invoke-virtual {v0}, Lcom/ext/networkplugin/SendThread;->IsConnected()Z

    move-result v0

    goto :goto_0
.end method

.method protected loop()V
    .locals 3
    .annotation system Ldalvik/annotation/Throws;
        value = {
            Ljava/io/IOException;
        }
    .end annotation

    .prologue
    .line 160
    iget-object v0, p0, Lcom/ext/networkplugin/ReceiverThread;->mSocket:Landroid/bluetooth/BluetoothSocket;

    invoke-virtual {v0}, Landroid/bluetooth/BluetoothSocket;->getInputStream()Ljava/io/InputStream;

    move-result-object v1

    .line 162
    iget-object v0, p0, Lcom/ext/networkplugin/ReceiverThread;->mManager:Lcom/ext/networkplugin/NetworkManager;

    invoke-virtual {v0}, Lcom/ext/networkplugin/NetworkManager;->GetFreeBuf()Lcom/ext/networkplugin/BufferWithSize;

    move-result-object v0

    .line 165
    :cond_0
    :goto_0
    :try_start_0
    iget-object v2, v0, Lcom/ext/networkplugin/BufferWithSize;->data:[B

    invoke-virtual {v1, v2}, Ljava/io/InputStream;->read([B)I

    move-result v2

    iput v2, v0, Lcom/ext/networkplugin/BufferWithSize;->size:I

    .line 166
    iget v2, v0, Lcom/ext/networkplugin/BufferWithSize;->size:I

    if-lez v2, :cond_0

    .line 167
    iget-object v2, p0, Lcom/ext/networkplugin/ReceiverThread;->mManager:Lcom/ext/networkplugin/NetworkManager;

    invoke-virtual {v2, v0}, Lcom/ext/networkplugin/NetworkManager;->AddRecvData(Lcom/ext/networkplugin/BufferWithSize;)V

    .line 168
    iget-object v0, p0, Lcom/ext/networkplugin/ReceiverThread;->mManager:Lcom/ext/networkplugin/NetworkManager;

    invoke-virtual {v0}, Lcom/ext/networkplugin/NetworkManager;->GetFreeBuf()Lcom/ext/networkplugin/BufferWithSize;
    :try_end_0
    .catch Ljava/io/IOException; {:try_start_0 .. :try_end_0} :catch_0

    move-result-object v0

    goto :goto_0

    .line 171
    :catch_0
    move-exception v0

    .line 174
    iget-object v0, p0, Lcom/ext/networkplugin/ReceiverThread;->mSocket:Landroid/bluetooth/BluetoothSocket;

    if-eqz v0, :cond_1

    .line 175
    iget-object v0, p0, Lcom/ext/networkplugin/ReceiverThread;->mSocket:Landroid/bluetooth/BluetoothSocket;

    invoke-virtual {v0}, Landroid/bluetooth/BluetoothSocket;->close()V

    .line 176
    :cond_1
    const/4 v0, 0x0

    iput-object v0, p0, Lcom/ext/networkplugin/ReceiverThread;->mSocket:Landroid/bluetooth/BluetoothSocket;

    .line 178
    return-void
.end method

.method public sendMessage(Lcom/ext/networkplugin/BufferWithSize;)V
    .locals 1
    .annotation system Ldalvik/annotation/Throws;
        value = {
            Ljava/io/IOException;
        }
    .end annotation

    .prologue
    .line 156
    iget-object v0, p0, Lcom/ext/networkplugin/ReceiverThread;->m_send_thread:Lcom/ext/networkplugin/SendThread;

    invoke-virtual {v0, p1}, Lcom/ext/networkplugin/SendThread;->AddData(Lcom/ext/networkplugin/BufferWithSize;)V

    .line 157
    return-void
.end method
