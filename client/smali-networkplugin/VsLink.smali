.class public Lcom/ext/networkplugin/VsLink;
.super Ljava/lang/Thread;
.source "VsLink.java"

# Online VS transport: replaces the Bluetooth RFCOMM stream with a WebSocket
# to GET /v2/vs/ws on the game server (vs_ws.py), so it runs through the same
# HTTP address / Cloudflare tunnel. This thread connects and writes; VsReader
# reads frames and calls handle().
#
# Binary frames, first byte = type:
#   to server:   'H' name | 'L' | 'J' room:int | 'D' data | 'K' | 'X'
#   from server: 'l' n {room:int len:byte name}... | 'P' [id] | 'M' id | 'E' | 'D' data | 'X'
#
# mode: 1 hosting, 2 browsing, 3 joining, 4 connected


# instance fields
.field public mgr:Lcom/ext/networkplugin/NetworkManager;

.field public volatile mode:I

.field public volatile running:Z

.field public volatile connected:Z

.field public volatile error:I

.field public volatile listPending:Z

.field public volatile joinRoom:I

.field public volatile bye:Z

.field public name:Ljava/lang/String;

.field public sock:Ljava/net/Socket;

.field public os:Ljava/io/OutputStream;

.field public in:Ljava/io/DataInputStream;

.field public out:Ljava/util/concurrent/LinkedBlockingQueue;

.field public volatile roomNames:Ljava/util/ArrayList;

.field public volatile roomIds:[I

.field public lastCtl:J

.field public lastList:J

.field public volatile joinStart:J


# direct methods
.method public constructor <init>(Lcom/ext/networkplugin/NetworkManager;ILjava/lang/String;)V
    .locals 2

    invoke-direct {p0}, Ljava/lang/Thread;-><init>()V

    iput-object p1, p0, Lcom/ext/networkplugin/VsLink;->mgr:Lcom/ext/networkplugin/NetworkManager;

    iput p2, p0, Lcom/ext/networkplugin/VsLink;->mode:I

    iput-object p3, p0, Lcom/ext/networkplugin/VsLink;->name:Ljava/lang/String;

    const/4 v0, 0x1

    iput-boolean v0, p0, Lcom/ext/networkplugin/VsLink;->running:Z

    iput-boolean v0, p0, Lcom/ext/networkplugin/VsLink;->listPending:Z

    const/4 v0, -0x1

    iput v0, p0, Lcom/ext/networkplugin/VsLink;->error:I

    new-instance v0, Ljava/util/concurrent/LinkedBlockingQueue;

    invoke-direct {v0}, Ljava/util/concurrent/LinkedBlockingQueue;-><init>()V

    iput-object v0, p0, Lcom/ext/networkplugin/VsLink;->out:Ljava/util/concurrent/LinkedBlockingQueue;

    new-instance v0, Ljava/util/ArrayList;

    invoke-direct {v0}, Ljava/util/ArrayList;-><init>()V

    iput-object v0, p0, Lcom/ext/networkplugin/VsLink;->roomNames:Ljava/util/ArrayList;

    const/4 v0, 0x0

    new-array v0, v0, [I

    iput-object v0, p0, Lcom/ext/networkplugin/VsLink;->roomIds:[I

    return-void
.end method

.method public static readLine(Ljava/io/File;)Ljava/lang/String;
    .locals 3

    const/4 v0, 0x0

    :try_start_0
    invoke-virtual {p0}, Ljava/io/File;->exists()Z

    move-result v1

    if-eqz v1, :cond_ret

    new-instance v1, Ljava/io/BufferedReader;

    new-instance v2, Ljava/io/FileReader;

    invoke-direct {v2, p0}, Ljava/io/FileReader;-><init>(Ljava/io/File;)V

    invoke-direct {v1, v2}, Ljava/io/BufferedReader;-><init>(Ljava/io/Reader;)V

    invoke-virtual {v1}, Ljava/io/BufferedReader;->readLine()Ljava/lang/String;

    move-result-object v0

    invoke-virtual {v1}, Ljava/io/BufferedReader;->close()V

    if-eqz v0, :cond_ret

    invoke-virtual {v0}, Ljava/lang/String;->trim()Ljava/lang/String;

    move-result-object v0

    invoke-virtual {v0}, Ljava/lang/String;->length()I

    move-result v1

    if-nez v1, :cond_ret

    const/4 v0, 0x0
    :try_end_0
    .catch Ljava/lang/Exception; {:try_start_0 .. :try_end_0} :catch_0

    :cond_ret
    return-object v0

    :catch_0
    const/4 v0, 0x0

    goto :cond_ret
.end method

# Server address: tekkenoffline/vs.txt ("host" or "host:port"), else the
# URL in tekkenoffline/server.txt, else tekken.g1nt0n1c.de:80.
.method public static resolve()Ljava/net/InetSocketAddress;
    .locals 8

    const-string v0, "tekken.g1nt0n1c.de"

    const/16 v1, 0x50

    sget-object v2, Lcom/unity3d/player/UnityPlayer;->currentActivity:Landroid/app/Activity;

    const/4 v3, 0x0

    invoke-virtual {v2, v3}, Landroid/app/Activity;->getExternalFilesDir(Ljava/lang/String;)Ljava/io/File;

    move-result-object v2

    new-instance v3, Ljava/io/File;

    const-string v4, "tekkenoffline/vs.txt"

    invoke-direct {v3, v2, v4}, Ljava/io/File;-><init>(Ljava/io/File;Ljava/lang/String;)V

    invoke-static {v3}, Lcom/ext/networkplugin/VsLink;->readLine(Ljava/io/File;)Ljava/lang/String;

    move-result-object v4

    if-nez v4, :cond_have

    new-instance v3, Ljava/io/File;

    const-string v4, "tekkenoffline/server.txt"

    invoke-direct {v3, v2, v4}, Ljava/io/File;-><init>(Ljava/io/File;Ljava/lang/String;)V

    invoke-static {v3}, Lcom/ext/networkplugin/VsLink;->readLine(Ljava/io/File;)Ljava/lang/String;

    move-result-object v4

    if-eqz v4, :cond_build

    :cond_have
    const-string v6, "://"

    invoke-virtual {v4, v6}, Ljava/lang/String;->indexOf(Ljava/lang/String;)I

    move-result v6

    if-ltz v6, :cond_noscheme

    add-int/lit8 v6, v6, 0x3

    invoke-virtual {v4, v6}, Ljava/lang/String;->substring(I)Ljava/lang/String;

    move-result-object v4

    :cond_noscheme
    const/16 v6, 0x2f

    invoke-virtual {v4, v6}, Ljava/lang/String;->indexOf(I)I

    move-result v6

    if-ltz v6, :cond_nopath

    const/4 v7, 0x0

    invoke-virtual {v4, v7, v6}, Ljava/lang/String;->substring(II)Ljava/lang/String;

    move-result-object v4

    :cond_nopath
    const/16 v6, 0x3a

    invoke-virtual {v4, v6}, Ljava/lang/String;->indexOf(I)I

    move-result v6

    if-ltz v6, :cond_noport

    add-int/lit8 v7, v6, 0x1

    invoke-virtual {v4, v7}, Ljava/lang/String;->substring(I)Ljava/lang/String;

    move-result-object v7

    invoke-static {v7}, Ljava/lang/Integer;->parseInt(Ljava/lang/String;)I

    move-result v1

    const/4 v7, 0x0

    invoke-virtual {v4, v7, v6}, Ljava/lang/String;->substring(II)Ljava/lang/String;

    move-result-object v4

    :cond_noport
    invoke-virtual {v4}, Ljava/lang/String;->length()I

    move-result v6

    if-eqz v6, :cond_build

    move-object v0, v4

    :cond_build
    invoke-static {v0, v1}, Ljava/net/InetSocketAddress;->createUnresolved(Ljava/lang/String;I)Ljava/net/InetSocketAddress;

    move-result-object v2

    return-object v2
.end method

# the game's v2 login token (written by Online.cs), or null
.method public static token()Ljava/lang/String;
    .locals 3

    sget-object v0, Lcom/unity3d/player/UnityPlayer;->currentActivity:Landroid/app/Activity;

    const/4 v1, 0x0

    invoke-virtual {v0, v1}, Landroid/app/Activity;->getExternalFilesDir(Ljava/lang/String;)Ljava/io/File;

    move-result-object v0

    new-instance v1, Ljava/io/File;

    const-string v2, "tekkenoffline/token.txt"

    invoke-direct {v1, v0, v2}, Ljava/io/File;-><init>(Ljava/io/File;Ljava/lang/String;)V

    invoke-static {v1}, Lcom/ext/networkplugin/VsLink;->readLine(Ljava/io/File;)Ljava/lang/String;

    move-result-object v0

    return-object v0
.end method

# tekkenoffline/vs_match.txt = the server's id of the current match, for Online.cs's result report
.method public static saveMatch(I)V
    .locals 4

    :try_start_0
    sget-object v0, Lcom/unity3d/player/UnityPlayer;->currentActivity:Landroid/app/Activity;

    const/4 v1, 0x0

    invoke-virtual {v0, v1}, Landroid/app/Activity;->getExternalFilesDir(Ljava/lang/String;)Ljava/io/File;

    move-result-object v0

    new-instance v1, Ljava/io/File;

    const-string v2, "tekkenoffline/vs_match.txt"

    invoke-direct {v1, v0, v2}, Ljava/io/File;-><init>(Ljava/io/File;Ljava/lang/String;)V

    new-instance v2, Ljava/io/FileWriter;

    invoke-direct {v2, v1}, Ljava/io/FileWriter;-><init>(Ljava/io/File;)V

    invoke-static {p0}, Ljava/lang/String;->valueOf(I)Ljava/lang/String;

    move-result-object v3

    invoke-virtual {v2, v3}, Ljava/io/FileWriter;->write(Ljava/lang/String;)V

    invoke-virtual {v2}, Ljava/io/FileWriter;->close()V
    :try_end_0
    .catch Ljava/lang/Exception; {:try_start_0 .. :try_end_0} :catch_0

    :catch_0
    return-void
.end method


# virtual methods
.method public join(I)V
    .locals 2

    iput p1, p0, Lcom/ext/networkplugin/VsLink;->joinRoom:I

    const-wide/16 v0, 0x0

    iput-wide v0, p0, Lcom/ext/networkplugin/VsLink;->joinStart:J

    iput-wide v0, p0, Lcom/ext/networkplugin/VsLink;->lastCtl:J

    const/4 v0, 0x3

    iput v0, p0, Lcom/ext/networkplugin/VsLink;->mode:I

    return-void
.end method

.method public refresh()V
    .locals 1

    const/4 v0, 0x1

    iput-boolean v0, p0, Lcom/ext/networkplugin/VsLink;->listPending:Z

    return-void
.end method

.method public shutdown()V
    .locals 1

    const/4 v0, 0x1

    iput-boolean v0, p0, Lcom/ext/networkplugin/VsLink;->bye:Z

    const/4 v0, 0x0

    iput-boolean v0, p0, Lcom/ext/networkplugin/VsLink;->running:Z

    return-void
.end method

# connect, WebSocket handshake, start the reader
.method public open()V
    .locals 8

    invoke-static {}, Lcom/ext/networkplugin/VsLink;->resolve()Ljava/net/InetSocketAddress;

    move-result-object v0

    invoke-virtual {v0}, Ljava/net/InetSocketAddress;->getHostString()Ljava/lang/String;

    move-result-object v1

    invoke-virtual {v0}, Ljava/net/InetSocketAddress;->getPort()I

    move-result v2

    new-instance v3, Ljava/net/Socket;

    invoke-direct {v3}, Ljava/net/Socket;-><init>()V

    iput-object v3, p0, Lcom/ext/networkplugin/VsLink;->sock:Ljava/net/Socket;

    new-instance v4, Ljava/net/InetSocketAddress;

    invoke-direct {v4, v1, v2}, Ljava/net/InetSocketAddress;-><init>(Ljava/lang/String;I)V

    const/16 v5, 0x1388

    invoke-virtual {v3, v4, v5}, Ljava/net/Socket;->connect(Ljava/net/SocketAddress;I)V

    const/4 v5, 0x1

    invoke-virtual {v3, v5}, Ljava/net/Socket;->setTcpNoDelay(Z)V

    invoke-virtual {v3}, Ljava/net/Socket;->getOutputStream()Ljava/io/OutputStream;

    move-result-object v4

    iput-object v4, p0, Lcom/ext/networkplugin/VsLink;->os:Ljava/io/OutputStream;

    new-instance v4, Ljava/io/DataInputStream;

    new-instance v5, Ljava/io/BufferedInputStream;

    invoke-virtual {v3}, Ljava/net/Socket;->getInputStream()Ljava/io/InputStream;

    move-result-object v6

    invoke-direct {v5, v6}, Ljava/io/BufferedInputStream;-><init>(Ljava/io/InputStream;)V

    invoke-direct {v4, v5}, Ljava/io/DataInputStream;-><init>(Ljava/io/InputStream;)V

    iput-object v4, p0, Lcom/ext/networkplugin/VsLink;->in:Ljava/io/DataInputStream;

    # request
    new-instance v5, Ljava/lang/StringBuilder;

    invoke-direct {v5}, Ljava/lang/StringBuilder;-><init>()V

    const-string v6, "GET /v2/vs/ws HTTP/1.1\r\nHost: "

    invoke-virtual {v5, v6}, Ljava/lang/StringBuilder;->append(Ljava/lang/String;)Ljava/lang/StringBuilder;

    invoke-virtual {v5, v1}, Ljava/lang/StringBuilder;->append(Ljava/lang/String;)Ljava/lang/StringBuilder;

    const/16 v6, 0x50

    if-eq v2, v6, :cond_port80

    const-string v6, ":"

    invoke-virtual {v5, v6}, Ljava/lang/StringBuilder;->append(Ljava/lang/String;)Ljava/lang/StringBuilder;

    invoke-virtual {v5, v2}, Ljava/lang/StringBuilder;->append(I)Ljava/lang/StringBuilder;

    :cond_port80
    invoke-static {}, Lcom/ext/networkplugin/VsLink;->token()Ljava/lang/String;

    move-result-object v6

    if-eqz v6, :cond_notoken

    const-string v7, "\r\nAuthorization: Bearer "

    invoke-virtual {v5, v7}, Ljava/lang/StringBuilder;->append(Ljava/lang/String;)Ljava/lang/StringBuilder;

    invoke-virtual {v5, v6}, Ljava/lang/StringBuilder;->append(Ljava/lang/String;)Ljava/lang/StringBuilder;

    :cond_notoken
    const-string v6, "\r\nUser-Agent: TekkenVS/1\r\nUpgrade: websocket\r\nConnection: Upgrade\r\nSec-WebSocket-Key: dGhlIHNhbXBsZSBub25jZQ==\r\nSec-WebSocket-Version: 13\r\n\r\n"

    invoke-virtual {v5, v6}, Ljava/lang/StringBuilder;->append(Ljava/lang/String;)Ljava/lang/StringBuilder;

    invoke-virtual {v5}, Ljava/lang/StringBuilder;->toString()Ljava/lang/String;

    move-result-object v5

    const-string v6, "UTF-8"

    invoke-virtual {v5, v6}, Ljava/lang/String;->getBytes(Ljava/lang/String;)[B

    move-result-object v5

    iget-object v6, p0, Lcom/ext/networkplugin/VsLink;->os:Ljava/io/OutputStream;

    invoke-virtual {v6, v5}, Ljava/io/OutputStream;->write([B)V

    invoke-virtual {v6}, Ljava/io/OutputStream;->flush()V

    # response headers: read until \r\n\r\n
    new-instance v5, Ljava/lang/StringBuilder;

    invoke-direct {v5}, Ljava/lang/StringBuilder;-><init>()V

    const/4 v6, 0x0

    :goto_hdr
    invoke-virtual {v4}, Ljava/io/DataInputStream;->readUnsignedByte()I

    move-result v7

    int-to-char v0, v7

    invoke-virtual {v5, v0}, Ljava/lang/StringBuilder;->append(C)Ljava/lang/StringBuilder;

    const/16 v0, 0xa

    if-ne v7, v0, :cond_notlf

    add-int/lit8 v6, v6, 0x1

    const/4 v0, 0x2

    if-ge v6, v0, :cond_hdrdone

    goto :goto_hdr

    :cond_notlf
    const/16 v0, 0xd

    if-eq v7, v0, :cond_cr

    const/4 v6, 0x0

    :cond_cr
    invoke-virtual {v5}, Ljava/lang/StringBuilder;->length()I

    move-result v0

    const/16 v7, 0x1000

    if-lt v0, v7, :goto_hdr

    :cond_hdrdone
    invoke-virtual {v5}, Ljava/lang/StringBuilder;->toString()Ljava/lang/String;

    move-result-object v5

    const-string v6, " 101"

    invoke-virtual {v5, v6}, Ljava/lang/String;->indexOf(Ljava/lang/String;)I

    move-result v6

    if-lez v6, :cond_bad

    const-string v6, "ws open"

    invoke-static {v6, v2}, Lcom/ext/networkplugin/NetworkManager;->dbg(Ljava/lang/String;I)V

    new-instance v5, Lcom/ext/networkplugin/VsReader;

    invoke-direct {v5, p0}, Lcom/ext/networkplugin/VsReader;-><init>(Lcom/ext/networkplugin/VsLink;)V

    invoke-virtual {v5}, Lcom/ext/networkplugin/VsReader;->start()V

    return-void

    :cond_bad
    new-instance v6, Ljava/io/IOException;

    const-string v7, "no websocket"

    invoke-direct {v6, v7}, Ljava/io/IOException;-><init>(Ljava/lang/String;)V

    throw v6
.end method

.method public run()V
    .locals 6

    :try_start_0
    invoke-virtual {p0}, Lcom/ext/networkplugin/VsLink;->open()V
    :try_end_0
    .catch Ljava/lang/Exception; {:try_start_0 .. :try_end_0} :catch_fatal

    :goto_loop
    iget-boolean v4, p0, Lcom/ext/networkplugin/VsLink;->running:Z

    if-eqz v4, :cond_done

    invoke-static {}, Landroid/os/SystemClock;->uptimeMillis()J

    move-result-wide v2

    :try_start_1
    invoke-virtual {p0, v2, v3}, Lcom/ext/networkplugin/VsLink;->tick(J)V

    # wait up to 10 ms for game data, then send everything queued
    iget-object v0, p0, Lcom/ext/networkplugin/VsLink;->out:Ljava/util/concurrent/LinkedBlockingQueue;

    const-wide/16 v4, 0xa

    sget-object v1, Ljava/util/concurrent/TimeUnit;->MILLISECONDS:Ljava/util/concurrent/TimeUnit;

    invoke-virtual {v0, v4, v5, v1}, Ljava/util/concurrent/LinkedBlockingQueue;->poll(JLjava/util/concurrent/TimeUnit;)Ljava/lang/Object;

    move-result-object v1

    :goto_send
    if-eqz v1, :cond_empty

    check-cast v1, [B

    const/16 v4, 0x44

    invoke-virtual {p0, v4, v1}, Lcom/ext/networkplugin/VsLink;->sendMsg(I[B)V

    invoke-static {}, Landroid/os/SystemClock;->uptimeMillis()J

    move-result-wide v2

    iput-wide v2, p0, Lcom/ext/networkplugin/VsLink;->lastCtl:J

    invoke-virtual {v0}, Ljava/util/concurrent/LinkedBlockingQueue;->poll()Ljava/lang/Object;

    move-result-object v1

    goto :goto_send
    :try_end_1
    .catch Ljava/lang/Exception; {:try_start_1 .. :try_end_1} :catch_io

    :cond_empty
    goto :goto_loop

    :catch_io
    move-exception v4

    const/4 v4, 0x0

    iput-boolean v4, p0, Lcom/ext/networkplugin/VsLink;->running:Z

    goto :goto_loop

    :cond_done
    iget-boolean v4, p0, Lcom/ext/networkplugin/VsLink;->bye:Z

    if-eqz v4, :cond_close

    :try_start_2
    const/16 v4, 0x58

    const/4 v5, 0x0

    invoke-virtual {p0, v4, v5}, Lcom/ext/networkplugin/VsLink;->sendMsg(I[B)V
    :try_end_2
    .catch Ljava/lang/Exception; {:try_start_2 .. :try_end_2} :catch_bye

    :cond_close
    const/4 v4, 0x0

    iput-boolean v4, p0, Lcom/ext/networkplugin/VsLink;->connected:Z

    :try_start_3
    iget-object v4, p0, Lcom/ext/networkplugin/VsLink;->sock:Ljava/net/Socket;

    if-eqz v4, :cond_ret

    invoke-virtual {v4}, Ljava/net/Socket;->close()V
    :try_end_3
    .catch Ljava/lang/Exception; {:try_start_3 .. :try_end_3} :cond_ret

    :cond_ret
    return-void

    :catch_bye
    move-exception v4

    goto :cond_close

    :catch_fatal
    move-exception v4

    const-string v5, "ws failed"

    const/4 v0, 0x0

    invoke-static {v5, v0}, Lcom/ext/networkplugin/NetworkManager;->dbg(Ljava/lang/String;I)V

    const/4 v4, 0x2

    iput v4, p0, Lcom/ext/networkplugin/VsLink;->error:I

    goto :cond_close
.end method

.method public tick(J)V
    .locals 8

    iget v0, p0, Lcom/ext/networkplugin/VsLink;->mode:I

    const/4 v1, 0x4

    if-eq v0, v1, :cond_conn

    # room list: every 300 ms while a search is pending, every 1.5 s while browsing
    iget-boolean v6, p0, Lcom/ext/networkplugin/VsLink;->listPending:Z

    const-wide/16 v4, 0x12c

    if-nez v6, :cond_listdue

    const/4 v1, 0x2

    if-ne v0, v1, :cond_nolist

    const-wide/16 v4, 0x5dc

    :cond_listdue
    iget-wide v2, p0, Lcom/ext/networkplugin/VsLink;->lastList:J

    sub-long v2, p1, v2

    cmp-long v6, v2, v4

    if-ltz v6, :cond_nolist

    iput-wide p1, p0, Lcom/ext/networkplugin/VsLink;->lastList:J

    const/16 v6, 0x4c

    const/4 v7, 0x0

    invoke-virtual {p0, v6, v7}, Lcom/ext/networkplugin/VsLink;->sendMsg(I[B)V

    :cond_nolist
    const/4 v1, 0x1

    if-ne v0, v1, :cond_nothost

    # hosting: register / keep the room alive every second
    iget-wide v2, p0, Lcom/ext/networkplugin/VsLink;->lastCtl:J

    sub-long v2, p1, v2

    const-wide/16 v4, 0x3e8

    cmp-long v6, v2, v4

    if-ltz v6, :cond_ret

    iput-wide p1, p0, Lcom/ext/networkplugin/VsLink;->lastCtl:J

    iget-object v6, p0, Lcom/ext/networkplugin/VsLink;->name:Ljava/lang/String;

    const-string v7, "UTF-8"

    invoke-virtual {v6, v7}, Ljava/lang/String;->getBytes(Ljava/lang/String;)[B

    move-result-object v6

    const/16 v7, 0x48

    invoke-virtual {p0, v7, v6}, Lcom/ext/networkplugin/VsLink;->sendMsg(I[B)V

    return-void

    :cond_nothost
    const/4 v1, 0x3

    if-ne v0, v1, :cond_ret

    # joining: (re)send the join every second, give up after 6 s
    iget-wide v2, p0, Lcom/ext/networkplugin/VsLink;->joinStart:J

    const-wide/16 v4, 0x0

    cmp-long v6, v2, v4

    if-nez v6, :cond_jsset

    iput-wide p1, p0, Lcom/ext/networkplugin/VsLink;->joinStart:J

    move-wide v2, p1

    :cond_jsset
    sub-long v2, p1, v2

    const-wide/16 v4, 0x1770

    cmp-long v6, v2, v4

    if-ltz v6, :cond_joinsend

    const/4 v6, 0x2

    iput v6, p0, Lcom/ext/networkplugin/VsLink;->error:I

    iput v6, p0, Lcom/ext/networkplugin/VsLink;->mode:I

    const-wide/16 v4, 0x0

    iput-wide v4, p0, Lcom/ext/networkplugin/VsLink;->joinStart:J

    return-void

    :cond_joinsend
    iget-wide v2, p0, Lcom/ext/networkplugin/VsLink;->lastCtl:J

    sub-long v2, p1, v2

    const-wide/16 v4, 0x3e8

    cmp-long v6, v2, v4

    if-ltz v6, :cond_ret

    iput-wide p1, p0, Lcom/ext/networkplugin/VsLink;->lastCtl:J

    const/4 v6, 0x4

    new-array v6, v6, [B

    invoke-static {v6}, Ljava/nio/ByteBuffer;->wrap([B)Ljava/nio/ByteBuffer;

    move-result-object v7

    iget v1, p0, Lcom/ext/networkplugin/VsLink;->joinRoom:I

    invoke-virtual {v7, v1}, Ljava/nio/ByteBuffer;->putInt(I)Ljava/nio/ByteBuffer;

    const/16 v7, 0x4a

    invoke-virtual {p0, v7, v6}, Lcom/ext/networkplugin/VsLink;->sendMsg(I[B)V

    return-void

    # connected: keepalive every 5 s when no data went out
    :cond_conn
    iget-wide v2, p0, Lcom/ext/networkplugin/VsLink;->lastCtl:J

    sub-long v2, p1, v2

    const-wide/16 v4, 0x1388

    cmp-long v6, v2, v4

    if-ltz v6, :cond_ret

    iput-wide p1, p0, Lcom/ext/networkplugin/VsLink;->lastCtl:J

    const/16 v6, 0x4b

    const/4 v7, 0x0

    invoke-virtual {p0, v6, v7}, Lcom/ext/networkplugin/VsLink;->sendMsg(I[B)V

    :cond_ret
    return-void
.end method

# one binary frame: type byte + body (may be null), masked with key 0
.method public sendMsg(I[B)V
    .locals 7

    const/4 v0, 0x0

    if-eqz p2, :cond_nobody

    array-length v0, p2

    :cond_nobody
    add-int/lit8 v1, v0, 0x1

    const/4 v2, 0x2

    const/16 v3, 0x7e

    if-lt v1, v3, :cond_short

    const/4 v2, 0x4

    :cond_short
    add-int/lit8 v3, v2, 0x4

    add-int v4, v3, v1

    new-array v4, v4, [B

    const/4 v5, 0x0

    const/16 v6, -0x7e

    aput-byte v6, v4, v5

    const/4 v5, 0x1

    const/4 v6, 0x2

    if-ne v2, v6, :cond_long

    or-int/lit16 v6, v1, 0x80

    int-to-byte v6, v6

    aput-byte v6, v4, v5

    goto :cond_lenok

    :cond_long
    const/4 v6, -0x2

    aput-byte v6, v4, v5

    shr-int/lit8 v6, v1, 0x8

    int-to-byte v6, v6

    const/4 v5, 0x2

    aput-byte v6, v4, v5

    int-to-byte v6, v1

    const/4 v5, 0x3

    aput-byte v6, v4, v5

    :cond_lenok
    int-to-byte v6, p1

    aput-byte v6, v4, v3

    if-eqz p2, :cond_write

    add-int/lit8 v3, v3, 0x1

    const/4 v5, 0x0

    invoke-static {p2, v5, v4, v3, v0}, Ljava/lang/System;->arraycopy(Ljava/lang/Object;ILjava/lang/Object;II)V

    :cond_write
    iget-object v5, p0, Lcom/ext/networkplugin/VsLink;->os:Ljava/io/OutputStream;

    invoke-virtual {v5, v4}, Ljava/io/OutputStream;->write([B)V

    invoke-virtual {v5}, Ljava/io/OutputStream;->flush()V

    return-void
.end method

# called by VsReader for each binary frame
.method public handle([BI)V
    .locals 6

    if-lez p2, :cond_ret

    const/4 v0, 0x0

    aget-byte v0, p1, v0

    iget v2, p0, Lcom/ext/networkplugin/VsLink;->mode:I

    const/16 v3, 0x44

    if-ne v0, v3, :cond_notdata

    const/4 v3, 0x4

    if-ne v2, v3, :cond_ret

    add-int/lit8 v4, p2, -0x1

    const/4 v5, 0x1

    invoke-virtual {p0, p1, v5, v4}, Lcom/ext/networkplugin/VsLink;->deliver([BII)V

    return-void

    :cond_notdata
    const/16 v3, 0x6c

    if-ne v0, v3, :cond_notlist

    const/4 v3, 0x4

    if-eq v2, v3, :cond_ret

    invoke-virtual {p0, p1, p2}, Lcom/ext/networkplugin/VsLink;->parseList([BI)V

    return-void

    :cond_notlist
    const/16 v3, 0x50

    if-ne v0, v3, :cond_notpair

    const/4 v3, 0x1

    if-eq v2, v3, :cond_pair

    const/4 v3, 0x3

    if-ne v2, v3, :cond_ret

    :cond_pair
    const/4 v3, 0x5

    if-lt p2, v3, :cond_noid

    invoke-static {p1}, Ljava/nio/ByteBuffer;->wrap([B)Ljava/nio/ByteBuffer;

    move-result-object v3

    const/4 v4, 0x1

    invoke-virtual {v3, v4}, Ljava/nio/ByteBuffer;->getInt(I)I

    move-result v3

    invoke-static {v3}, Lcom/ext/networkplugin/VsLink;->saveMatch(I)V

    :cond_noid
    const/4 v3, 0x4

    iput v3, p0, Lcom/ext/networkplugin/VsLink;->mode:I

    const/4 v3, 0x1

    iput-boolean v3, p0, Lcom/ext/networkplugin/VsLink;->connected:Z

    const-string v3, "paired"

    invoke-static {v3, v2}, Lcom/ext/networkplugin/NetworkManager;->dbg(Ljava/lang/String;I)V

    return-void

    :cond_notpair
    const/16 v3, 0x45

    if-ne v0, v3, :cond_noterr

    const/4 v3, 0x3

    if-ne v2, v3, :cond_ret

    const/4 v3, 0x2

    iput v3, p0, Lcom/ext/networkplugin/VsLink;->error:I

    iput v3, p0, Lcom/ext/networkplugin/VsLink;->mode:I

    const-wide/16 v4, 0x0

    iput-wide v4, p0, Lcom/ext/networkplugin/VsLink;->joinStart:J

    return-void

    :cond_noterr
    const/16 v3, 0x4d

    if-ne v0, v3, :cond_notnext

    # 'M' + id: the server's match id for a rematch on this connection
    const/4 v3, 0x5

    if-lt p2, v3, :cond_ret

    invoke-static {p1}, Ljava/nio/ByteBuffer;->wrap([B)Ljava/nio/ByteBuffer;

    move-result-object v3

    const/4 v4, 0x1

    invoke-virtual {v3, v4}, Ljava/nio/ByteBuffer;->getInt(I)I

    move-result v3

    invoke-static {v3}, Lcom/ext/networkplugin/VsLink;->saveMatch(I)V

    return-void

    :cond_notnext
    const/16 v3, 0x58

    if-ne v0, v3, :cond_ret

    const/4 v3, 0x4

    if-ne v2, v3, :cond_ret

    invoke-virtual {p0}, Lcom/ext/networkplugin/VsLink;->lost()V

    :cond_ret
    return-void
.end method

# peer left or the socket closed
.method public lost()V
    .locals 1

    const/4 v0, 0x0

    iput-boolean v0, p0, Lcom/ext/networkplugin/VsLink;->connected:Z

    iput-boolean v0, p0, Lcom/ext/networkplugin/VsLink;->running:Z

    return-void
.end method

.method public parseList([BI)V
    .locals 10

    const/4 v0, 0x1

    aget-byte v0, p1, v0

    and-int/lit16 v0, v0, 0xff

    new-array v1, v0, [I

    new-instance v2, Ljava/util/ArrayList;

    invoke-direct {v2}, Ljava/util/ArrayList;-><init>()V

    invoke-static {p1}, Ljava/nio/ByteBuffer;->wrap([B)Ljava/nio/ByteBuffer;

    move-result-object v3

    const/4 v4, 0x2

    const/4 v5, 0x0

    :goto_0
    if-ge v5, v0, :cond_done

    add-int/lit8 v6, v4, 0x5

    if-gt v6, p2, :cond_done

    invoke-virtual {v3, v4}, Ljava/nio/ByteBuffer;->getInt(I)I

    move-result v6

    aput v6, v1, v5

    add-int/lit8 v4, v4, 0x4

    aget-byte v6, p1, v4

    and-int/lit16 v6, v6, 0xff

    add-int/lit8 v4, v4, 0x1

    add-int v7, v4, v6

    if-gt v7, p2, :cond_done

    new-instance v7, Ljava/lang/String;

    const-string v8, "UTF-8"

    invoke-direct {v7, p1, v4, v6, v8}, Ljava/lang/String;-><init>([BIILjava/lang/String;)V

    invoke-virtual {v2, v7}, Ljava/util/ArrayList;->add(Ljava/lang/Object;)Z

    add-int/2addr v4, v6

    add-int/lit8 v5, v5, 0x1

    goto :goto_0

    :cond_done
    iput-object v1, p0, Lcom/ext/networkplugin/VsLink;->roomIds:[I

    iput-object v2, p0, Lcom/ext/networkplugin/VsLink;->roomNames:Ljava/util/ArrayList;

    const/4 v0, 0x0

    iput-boolean v0, p0, Lcom/ext/networkplugin/VsLink;->listPending:Z

    return-void
.end method

.method public deliver([BII)V
    .locals 4

    iget-object v0, p0, Lcom/ext/networkplugin/VsLink;->mgr:Lcom/ext/networkplugin/NetworkManager;

    invoke-virtual {v0}, Lcom/ext/networkplugin/NetworkManager;->GetFreeBuf()Lcom/ext/networkplugin/BufferWithSize;

    move-result-object v1

    iget-object v2, v1, Lcom/ext/networkplugin/BufferWithSize;->data:[B

    array-length v3, v2

    if-le p3, v3, :cond_fit

    move p3, v3

    :cond_fit
    const/4 v3, 0x0

    invoke-static {p1, p2, v2, v3, p3}, Ljava/lang/System;->arraycopy(Ljava/lang/Object;ILjava/lang/Object;II)V

    iput p3, v1, Lcom/ext/networkplugin/BufferWithSize;->size:I

    invoke-virtual {v0, v1}, Lcom/ext/networkplugin/NetworkManager;->AddRecvData(Lcom/ext/networkplugin/BufferWithSize;)V

    return-void
.end method
