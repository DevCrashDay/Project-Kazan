.class Lcom/ext/networkplugin/BufferWithSize;
.super Ljava/lang/Object;
.source "NetworkManager.java"


# instance fields
.field public data:[B

.field public size:I


# direct methods
.method public constructor <init>()V
    .locals 1

    .prologue
    .line 133
    invoke-direct {p0}, Ljava/lang/Object;-><init>()V

    .line 134
    const/16 v0, 0x400

    new-array v0, v0, [B

    iput-object v0, p0, Lcom/ext/networkplugin/BufferWithSize;->data:[B

    .line 135
    iget-object v0, p0, Lcom/ext/networkplugin/BufferWithSize;->data:[B

    array-length v0, v0

    iput v0, p0, Lcom/ext/networkplugin/BufferWithSize;->size:I

    .line 136
    return-void
.end method
