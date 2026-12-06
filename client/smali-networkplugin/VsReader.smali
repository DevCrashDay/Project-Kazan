.class public Lcom/ext/networkplugin/VsReader;
.super Ljava/lang/Thread;
.source "VsReader.java"

# Reads WebSocket frames for VsLink and hands binary ones to VsLink.handle().


# instance fields
.field public link:Lcom/ext/networkplugin/VsLink;


# direct methods
.method public constructor <init>(Lcom/ext/networkplugin/VsLink;)V
    .locals 0

    invoke-direct {p0}, Ljava/lang/Thread;-><init>()V

    iput-object p1, p0, Lcom/ext/networkplugin/VsReader;->link:Lcom/ext/networkplugin/VsLink;

    return-void
.end method


# virtual methods
.method public run()V
    .locals 6

    iget-object v0, p0, Lcom/ext/networkplugin/VsReader;->link:Lcom/ext/networkplugin/VsLink;

    iget-object v1, v0, Lcom/ext/networkplugin/VsLink;->in:Ljava/io/DataInputStream;

    const/16 v2, 0x1000

    new-array v2, v2, [B

    :try_start_0
    :goto_loop
    invoke-virtual {v1}, Ljava/io/DataInputStream;->readUnsignedByte()I

    move-result v3

    invoke-virtual {v1}, Ljava/io/DataInputStream;->readUnsignedByte()I

    move-result v4

    and-int/lit8 v5, v4, 0x7f

    const/16 v4, 0x7e

    if-lt v5, v4, :cond_lenok

    if-ne v5, v4, :cond_exit

    invoke-virtual {v1}, Ljava/io/DataInputStream;->readUnsignedShort()I

    move-result v5

    :cond_lenok
    array-length v4, v2

    if-gt v5, v4, :cond_exit

    const/4 v4, 0x0

    invoke-virtual {v1, v2, v4, v5}, Ljava/io/DataInputStream;->readFully([BII)V

    and-int/lit8 v3, v3, 0xf

    const/16 v4, 0x8

    if-eq v3, v4, :cond_exit

    const/4 v4, 0x2

    if-ne v3, v4, :goto_loop

    invoke-virtual {v0, v2, v5}, Lcom/ext/networkplugin/VsLink;->handle([BI)V

    goto :goto_loop
    :try_end_0
    .catch Ljava/lang/Exception; {:try_start_0 .. :try_end_0} :cond_exit

    :cond_exit
    invoke-virtual {v0}, Lcom/ext/networkplugin/VsLink;->lost()V

    return-void
.end method
