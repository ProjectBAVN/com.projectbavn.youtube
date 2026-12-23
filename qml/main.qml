import QtQuick 2.4
import QtQuick.Window 2.0

Window {
    id: root
    width: 800
    height: 480
    visible: true
    flags: Qt.FramelessWindowHint
    color: "transparent"

    property color ink: "#edf4f3"
    property color mutedInk: "#8a9ba8"
    property color coral: "#ff4d5a"
    property color mint: "#b5e3d4"
    property color glass: "#121b26"
    property color glassHover: "#1b2938"
    property string face: "Tahoma"
    property int activeTab: 0 // 0 = Tendencias, 1 = Buscar, 2 = Reproduciendo
    property bool fullscreen: false
    property bool hudVisible: true
    property bool errorDialogVisible: false
    property string errorDialogText: ""

    onFullscreenChanged: YouTube.setStatusBarVisible(!root.fullscreen)

    Connections {
        target: YouTube
        onPlaybackError: {
            root.fullscreen = false
            root.activeTab = 0
            root.errorDialogText = message
            root.errorDialogVisible = true
        }
    }

    function showHud() {
        root.hudVisible = true
        hudTimer.restart()
    }

    Timer {
        id: hudTimer
        interval: 4000
        onTriggered: root.hudVisible = false
    }

    function fmtSec(sec) {
        var s = Math.max(0, Math.floor(sec))
        var m = Math.floor(s / 60)
        var r = s % 60
        return m + ":" + (r < 10 ? "0" + r : r)
    }

    function runSearch(q) {
        if (q.length === 0)
            return
        root.activeTab = 0
        YouTube.search(q)
    }

    function backspaceSearch() {
        var cur = searchInput.cursorPosition
        if (cur <= 0)
            return
        var t = searchInput.text
        searchInput.text = t.slice(0, cur - 1) + t.slice(cur)
        searchInput.cursorPosition = cur - 1
    }

    Rectangle {
        anchors.fill: parent
        anchors.topMargin: root.fullscreen ? 0 : 48
        gradient: Gradient {
            GradientStop { position: 0.0; color: "#0b1017" }
            GradientStop { position: 1.0; color: "#131c27" }
        }

        // Left CarPlay-style vertical dock (68px)
        Rectangle {
            id: dock
            anchors.left: parent.left
            anchors.top: parent.top
            anchors.bottom: parent.bottom
            width: 68
            color: "#0e151f"

            Rectangle {
                anchors.right: parent.right
                anchors.top: parent.top
                anchors.bottom: parent.bottom
                width: 1
                color: "#1e2a38"
            }

            Column {
                anchors.top: parent.top
                anchors.topMargin: 16
                anchors.horizontalCenter: parent.horizontalCenter
                spacing: 14

                // Home / Launcher
                Item {
                    width: 68
                    height: 48
                    Rectangle {
                        width: 44
                        height: 44
                        radius: 13
                        anchors.centerIn: parent
                        color: homeHit.pressed ? "#1c2c3b" : "transparent"
                        Canvas {
                            width: 22
                            height: 22
                            anchors.centerIn: parent
                            property int repaintTick: YouTube.repaintTick
                            onRepaintTickChanged: requestPaint()
                            onPaint: {
                                var ctx = getContext("2d")
                                ctx.clearRect(0, 0, width, height)
                                ctx.fillStyle = "#8a9ba8"
                                ctx.fillRect(2, 2, 7, 7)
                                ctx.fillRect(13, 2, 7, 7)
                                ctx.fillRect(2, 13, 7, 7)
                                ctx.fillRect(13, 13, 7, 7)
                            }
                        }
                    }
                    MouseArea {
                        id: homeHit
                        anchors.fill: parent
                        onClicked: AppBridge.returnToLauncher()
                    }
                }

                // Navigation tabs: Trending (0), Search (1), Now Playing (2), Account/QR (3)
                Repeater {
                    model: [
                        { tab: 0, kind: "feed" },
                        { tab: 1, kind: "search" },
                        { tab: 2, kind: "play" },
                        { tab: 3, kind: "account" }
                    ]
                    Item {
                        width: 68
                        height: 48
                        property bool active: root.activeTab === modelData.tab

                        Rectangle {
                            anchors.left: parent.left
                            anchors.verticalCenter: parent.verticalCenter
                            width: 3
                            height: 24
                            radius: 2
                            color: root.coral
                            visible: parent.active
                        }

                        Rectangle {
                            width: 44
                            height: 44
                            radius: 13
                            anchors.centerIn: parent
                            color: parent.active ? "#261820" : (tabHit.pressed ? "#182430" : "transparent")

                            Canvas {
                                width: 22
                                height: 22
                                anchors.centerIn: parent
                                property string kind: modelData.kind
                                property bool lit: parent.parent.active
                                property int repaintTick: YouTube.repaintTick
                                onLitChanged: requestPaint()
                                onRepaintTickChanged: requestPaint()
                                onPaint: {
                                    var ctx = getContext("2d")
                                    ctx.clearRect(0, 0, width, height)
                                    var c = lit ? "#ff4d5a" : "#8a9ba8"
                                    ctx.strokeStyle = c
                                    ctx.fillStyle = c
                                    ctx.lineWidth = 2.2
                                    ctx.lineCap = "round"
                                    if (kind === "feed") {
                                        ctx.fillRect(3, 4, 16, 3)
                                        ctx.fillRect(3, 10, 16, 3)
                                        ctx.fillRect(3, 16, 11, 3)
                                    } else if (kind === "search") {
                                        ctx.beginPath()
                                        ctx.arc(9.5, 9.5, 6, 0, Math.PI * 2)
                                        ctx.stroke()
                                        ctx.beginPath()
                                        ctx.moveTo(14, 14)
                                        ctx.lineTo(19, 19)
                                        ctx.stroke()
                                    } else if (kind === "play") {
                                        ctx.beginPath()
                                        ctx.moveTo(6, 4)
                                        ctx.lineTo(18, 11)
                                        ctx.lineTo(6, 18)
                                        ctx.closePath()
                                        ctx.fill()
                                    } else {
                                        ctx.beginPath()
                                        ctx.arc(11, 7.5, 3.6, 0, Math.PI * 2)
                                        ctx.stroke()
                                        ctx.beginPath()
                                        ctx.arc(11, 19, 6.5, Math.PI * 1.1, Math.PI * 1.9)
                                        ctx.stroke()
                                    }
                                }
                            }

                            Rectangle {
                                visible: modelData.kind === "account" && (YouTube.signedIn || YouTube.authRequired)
                                width: 7; height: 7; radius: 4
                                anchors.right: parent.right
                                anchors.top: parent.top
                                anchors.margins: 5
                                color: YouTube.signedIn ? "#2fb370" : "#f0c475"
                            }
                        }

                        MouseArea {
                            id: tabHit
                            anchors.fill: parent
                            onClicked: {
                                root.activeTab = modelData.tab
                                if (modelData.tab === 0 && YouTube.items.length === 0)
                                    YouTube.loadTrending()
                            }
                        }
                    }
                }
            }

            // Refresh trending at bottom
            Item {
                anchors.bottom: parent.bottom
                anchors.bottomMargin: 16
                anchors.horizontalCenter: parent.horizontalCenter
                width: 68
                height: 46
                opacity: YouTube.busy ? 0.45 : 1.0

                Rectangle {
                    width: 42
                    height: 42
                    radius: 12
                    anchors.centerIn: parent
                    color: refHit.pressed ? "#1c2c3b" : "transparent"
                    Canvas {
                        width: 20
                        height: 20
                        anchors.centerIn: parent
                        property int repaintTick: YouTube.repaintTick
                        onRepaintTickChanged: requestPaint()
                        onPaint: {
                            var ctx = getContext("2d")
                            ctx.clearRect(0, 0, width, height)
                            ctx.strokeStyle = "#8a9ba8"
                            ctx.lineWidth = 2.1
                            ctx.lineCap = "round"
                            ctx.beginPath()
                            ctx.arc(10, 10, 6.5, 0.4, Math.PI * 1.75)
                            ctx.stroke()
                            ctx.beginPath()
                            ctx.moveTo(14, 2.5)
                            ctx.lineTo(16, 6.5)
                            ctx.lineTo(12, 7)
                            ctx.stroke()
                        }
                    }
                }
                MouseArea {
                    id: refHit
                    anchors.fill: parent
                    enabled: !YouTube.busy
                    onClicked: {
                        root.activeTab = 0
                        YouTube.loadTrending()
                    }
                }
            }
        }

        // Main Workspace
        Item {
            anchors.left: dock.right
            anchors.right: parent.right
            anchors.top: parent.top
            anchors.bottom: parent.bottom
            anchors.margins: 18

            // Header row
            Item {
                id: headerRow
                anchors.left: parent.left
                anchors.right: parent.right
                anchors.top: parent.top
                height: 34

                Row {
                    anchors.left: parent.left
                    anchors.verticalCenter: parent.verticalCenter
                    spacing: 10

                    Rectangle {
                        width: 28
                        height: 20
                        radius: 6
                        color: root.coral
                        anchors.verticalCenter: parent.verticalCenter
                        Text {
                            anchors.centerIn: parent
                            text: "▶"
                            color: "#ffffff"
                            font.pixelSize: 11
                        }
                    }

                    Text {
                        text: root.activeTab === 0 ? "YouTube"
                            : (root.activeTab === 1 ? "Buscar"
                            : (root.activeTab === 2 ? "Reproduciendo" : "Cuenta"))
                        color: root.ink
                        font.family: root.face
                        font.pixelSize: 22
                        font.bold: true
                        anchors.verticalCenter: parent.verticalCenter
                    }

                    Rectangle {
                        visible: YouTube.authRequired && !YouTube.signedIn && root.activeTab !== 3
                        height: 26
                        width: qrPillTxt.implicitWidth + 18
                        radius: 13
                        color: root.coral
                        anchors.verticalCenter: parent.verticalCenter
                        Text {
                            id: qrPillTxt
                            anchors.centerIn: parent
                            text: "Iniciar sesión QR"
                            color: "#ffffff"
                            font.family: root.face
                            font.pixelSize: 11
                            font.bold: true
                        }
                        MouseArea {
                            anchors.fill: parent
                            onClicked: {
                                root.activeTab = 3
                                YouTube.startQrLogin()
                            }
                        }
                    }
                }

                Text {
                    anchors.right: parent.right
                    anchors.verticalCenter: parent.verticalCenter
                    width: 340
                    horizontalAlignment: Text.AlignRight
                    elide: Text.ElideRight
                    text: YouTube.status
                    textFormat: Text.PlainText
                    color: YouTube.busy ? root.coral : root.mutedInk
                    font.family: root.face
                    font.pixelSize: 13
                }
            }

            // TAB 0: Video Feed (Trending / Search Results)
            Item {
                visible: root.activeTab === 0
                anchors.left: parent.left
                anchors.right: parent.right
                anchors.top: headerRow.bottom
                anchors.bottom: miniPlayer.visible ? miniPlayer.top : parent.bottom
                anchors.topMargin: 12
                anchors.bottomMargin: miniPlayer.visible ? 10 : 0

                Text {
                    anchors.centerIn: parent
                    visible: feedList.count === 0
                    text: YouTube.busy ? YouTube.status : "Sin videos disponibles"
                    color: root.mutedInk
                    font.family: root.face
                    font.pixelSize: 16
                }

                ListView {
                    id: feedList
                    anchors.fill: parent
                    spacing: 8
                    clip: true
                    boundsBehavior: Flickable.StopAtBounds
                    model: YouTube.items

                    delegate: Rectangle {
                        width: feedList.width
                        height: 80
                        radius: 14
                        property var vid: modelData
                        property bool isCurrent: YouTube.currentVideoId.length > 0 && vid.videoId === YouTube.currentVideoId
                        color: rowHit.pressed ? root.glassHover : (isCurrent ? "#261820" : root.glass)

                        Rectangle {
                            id: thumbBox
                            width: 118
                            height: 64
                            radius: 10
                            anchors.left: parent.left
                            anchors.leftMargin: 8
                            anchors.verticalCenter: parent.verticalCenter
                            color: "#0b1017"
                            clip: true

                            Image {
                                anchors.fill: parent
                                fillMode: Image.PreserveAspectCrop
                                source: vid.thumbPath || ""
                                visible: status === Image.Ready
                            }

                            Text {
                                anchors.centerIn: parent
                                visible: !vid.thumbPath
                                text: "YT"
                                color: root.mutedInk
                                font.family: root.face
                                font.pixelSize: 16
                                font.bold: true
                            }

                            Rectangle {
                                anchors.right: parent.right
                                anchors.bottom: parent.bottom
                                anchors.margins: 4
                                height: 18
                                width: durText.implicitWidth + 10
                                radius: 5
                                color: "#cc0b1017"
                                Text {
                                    id: durText
                                    anchors.centerIn: parent
                                    text: vid.durationText || ""
                                    color: "#ffffff"
                                    font.family: root.face
                                    font.pixelSize: 11
                                    font.bold: true
                                }
                            }
                        }

                        Column {
                            anchors.left: thumbBox.right
                            anchors.leftMargin: 14
                            anchors.right: parent.right
                            anchors.rightMargin: 14
                            anchors.verticalCenter: parent.verticalCenter
                            spacing: 4

                            Text {
                                width: parent.width
                                text: vid.title || ""
                                textFormat: Text.PlainText
                                color: isCurrent ? root.coral : root.ink
                                font.family: root.face
                                font.pixelSize: 15
                                font.bold: true
                                maximumLineCount: 2
                                wrapMode: Text.WordWrap
                                elide: Text.ElideRight
                            }

                            Text {
                                width: parent.width
                                text: vid.channel || ""
                                textFormat: Text.PlainText
                                color: root.mutedInk
                                font.family: root.face
                                font.pixelSize: 12
                                elide: Text.ElideRight
                            }
                        }

                        MouseArea {
                            id: rowHit
                            anchors.fill: parent
                            onClicked: {
                                YouTube.playIndex(index)
                                root.fullscreen = true
                                root.showHud()
                            }
                        }
                    }
                }
            }

            // TAB 1: Search + Quick Chips + Touch Keyboard
            Column {
                visible: root.activeTab === 1
                anchors.left: parent.left
                anchors.right: parent.right
                anchors.top: headerRow.bottom
                anchors.bottom: parent.bottom
                anchors.topMargin: 10
                spacing: 8

                Rectangle {
                    width: parent.width
                    height: 44
                    radius: 12
                    color: root.glass
                    border.width: searchInput.activeFocus ? 2 : 0
                    border.color: root.coral

                    Text {
                        anchors.left: parent.left
                        anchors.leftMargin: 14
                        anchors.verticalCenter: parent.verticalCenter
                        visible: searchInput.text.length === 0
                        text: "Buscar música, canales o podcasts…"
                        color: root.mutedInk
                        font.family: root.face
                        font.pixelSize: 15
                    }

                    TextInput {
                        id: searchInput
                        anchors.left: parent.left
                        anchors.right: searchGoBtn.left
                        anchors.leftMargin: 14
                        anchors.rightMargin: 8
                        anchors.verticalCenter: parent.verticalCenter
                        color: root.ink
                        font.family: root.face
                        font.pixelSize: 18
                        clip: true
                        onAccepted: root.runSearch(searchInput.text)
                    }

                    Rectangle {
                        id: searchGoBtn
                        width: 86
                        height: 32
                        radius: 9
                        anchors.right: parent.right
                        anchors.rightMargin: 6
                        anchors.verticalCenter: parent.verticalCenter
                        color: searchGoHit.pressed ? "#d93b47" : root.coral
                        Text {
                            anchors.centerIn: parent
                            text: "Buscar"
                            color: "#ffffff"
                            font.family: root.face
                            font.pixelSize: 13
                            font.bold: true
                        }
                        MouseArea {
                            id: searchGoHit
                            anchors.fill: parent
                            onClicked: root.runSearch(searchInput.text)
                        }
                    }
                }

                // Quick genre chips
                Row {
                    spacing: 8
                    Repeater {
                        model: ["Lofi", "Reggaeton", "Salsa", "Rock", "Electronica", "Podcasts"]
                        Rectangle {
                            height: 30
                            width: chipTxt.implicitWidth + 20
                            radius: 15
                            color: chipHit.pressed ? root.glassHover : "#182432"
                            Text {
                                id: chipTxt
                                anchors.centerIn: parent
                                text: modelData
                                color: root.ink
                                font.family: root.face
                                font.pixelSize: 12
                            }
                            MouseArea {
                                id: chipHit
                                anchors.fill: parent
                                onClicked: {
                                    searchInput.text = modelData
                                    root.runSearch(modelData)
                                }
                            }
                        }
                    }
                }

                // Touch QWERTY keyboard
                Repeater {
                    model: ["1234567890", "qwertyuiop", "asdfghjkl", "zxcvbnm"]
                    Row {
                        id: kRow
                        property string chars: modelData
                        anchors.horizontalCenter: parent.horizontalCenter
                        spacing: 6
                        Repeater {
                            model: kRow.chars.length
                            Rectangle {
                                width: 61
                                height: 39
                                radius: 8
                                color: kHit.pressed ? "#2a3e52" : "#1a2634"
                                property string ch: kRow.chars.charAt(index)
                                Text {
                                    anchors.centerIn: parent
                                    text: ch
                                    color: root.ink
                                    font.family: root.face
                                    font.pixelSize: 17
                                }
                                MouseArea {
                                    id: kHit
                                    anchors.fill: parent
                                    onClicked: searchInput.insert(searchInput.cursorPosition, ch)
                                }
                            }
                        }
                    }
                }

                Row {
                    anchors.horizontalCenter: parent.horizontalCenter
                    spacing: 8
                    Rectangle {
                        width: 110; height: 38; radius: 9
                        color: clrHit.pressed ? "#2a3e52" : "#1a2634"
                        Text { anchors.centerIn: parent; text: "Limpiar"; color: root.mutedInk; font.family: root.face; font.pixelSize: 14 }
                        MouseArea { id: clrHit; anchors.fill: parent; onClicked: searchInput.text = "" }
                    }
                    Rectangle {
                        width: 240; height: 38; radius: 9
                        color: spHit.pressed ? "#2a3e52" : "#1a2634"
                        Text { anchors.centerIn: parent; text: "Espacio"; color: root.ink; font.family: root.face; font.pixelSize: 14 }
                        MouseArea { id: spHit; anchors.fill: parent; onClicked: searchInput.insert(searchInput.cursorPosition, " ") }
                    }
                    Rectangle {
                        width: 110; height: 38; radius: 9
                        color: bkHit.pressed ? "#2a3e52" : "#1a2634"
                        Text { anchors.centerIn: parent; text: "Borrar"; color: root.ink; font.family: root.face; font.pixelSize: 14 }
                        MouseArea { id: bkHit; anchors.fill: parent; onClicked: root.backspaceSearch() }
                    }
                    Rectangle {
                        width: 120; height: 38; radius: 9
                        color: goHit2.pressed ? "#d93b47" : root.coral
                        Text { anchors.centerIn: parent; text: "Ir"; color: "#ffffff"; font.family: root.face; font.pixelSize: 14; font.bold: true }
                        MouseArea { id: goHit2; anchors.fill: parent; onClicked: root.runSearch(searchInput.text) }
                    }
                }
            }

            // TAB 2: CarPlay Now Playing
            Item {
                visible: root.activeTab === 2
                anchors.left: parent.left
                anchors.right: parent.right
                anchors.top: headerRow.bottom
                anchors.bottom: parent.bottom
                anchors.topMargin: 12

                Rectangle {
                    anchors.fill: parent
                    radius: 18
                    color: root.glass

                    Text {
                        anchors.centerIn: parent
                        visible: YouTube.currentVideoId.length === 0
                        text: "Elige un video en Tendencias o Buscar"
                        color: root.mutedInk
                        font.family: root.face
                        font.pixelSize: 17
                    }

                    Item {
                        anchors.fill: parent
                        anchors.margins: 22
                        visible: YouTube.currentVideoId.length > 0

                        Rectangle {
                            id: artCard
                            width: 352
                            height: 198
                            radius: 14
                            anchors.left: parent.left
                            anchors.top: parent.top
                            color: (YouTube.playing && YouTube.videoFrameUrl.length === 0) ? "#010203" : "#0b1017"
                            clip: true

                            Image {
                                anchors.fill: parent
                                fillMode: Image.PreserveAspectFit
                                cache: YouTube.videoFrameUrl.length === 0
                                source: YouTube.videoFrameUrl || YouTube.currentThumb || ""
                                visible: status === Image.Ready && !(YouTube.playing && YouTube.videoFrameUrl.length === 0)
                            }
                            Text {
                                anchors.centerIn: parent
                                visible: !YouTube.videoFrameUrl && !YouTube.currentThumb
                                text: "▶"
                                color: root.coral
                                font.pixelSize: 40
                            }
                            Rectangle {
                                anchors.right: parent.right
                                anchors.bottom: parent.bottom
                                anchors.margins: 8
                                height: 26
                                width: fsBadge.implicitWidth + 16
                                radius: 8
                                color: "#cc0b1017"
                                Text {
                                    id: fsBadge
                                    anchors.centerIn: parent
                                    text: "Ampliar"
                                    color: "#ffffff"
                                    font.family: root.face
                                    font.pixelSize: 11
                                    font.bold: true
                                }
                            }
                            MouseArea {
                                anchors.fill: parent
                                onClicked: {
                                    root.fullscreen = true
                                    root.showHud()
                                }
                            }
                        }

                        Column {
                            anchors.left: artCard.right
                            anchors.leftMargin: 20
                            anchors.right: parent.right
                            anchors.top: artCard.top
                            spacing: 8

                            Rectangle {
                                height: 24
                                width: modeTxt.implicitWidth + 16
                                radius: 12
                                color: "#261820"
                                Text {
                                    id: modeTxt
                                    anchors.centerIn: parent
                                    text: YouTube.paused ? "EN PAUSA" : (YouTube.playing ? "VIDEO" : "LISTO")
                                    color: root.coral
                                    font.family: root.face
                                    font.pixelSize: 11
                                    font.bold: true
                                }
                            }

                            Text {
                                width: parent.width
                                text: YouTube.currentTitle
                                textFormat: Text.PlainText
                                color: root.ink
                                font.family: root.face
                                font.pixelSize: 19
                                font.bold: true
                                maximumLineCount: 2
                                wrapMode: Text.WordWrap
                                elide: Text.ElideRight
                            }

                            Text {
                                width: parent.width
                                text: YouTube.currentChannel
                                textFormat: Text.PlainText
                                color: root.mutedInk
                                font.family: root.face
                                font.pixelSize: 14
                                elide: Text.ElideRight
                            }
                        }

                        // Progress bar
                        Item {
                            id: progArea
                            anchors.left: parent.left
                            anchors.right: parent.right
                            anchors.bottom: transportRow.top
                            anchors.bottomMargin: 22
                            height: 28

                            Rectangle {
                                id: trackBg
                                anchors.left: parent.left
                                anchors.right: parent.right
                                anchors.top: parent.top
                                height: 6
                                radius: 3
                                color: "#223040"

                                Rectangle {
                                    height: parent.height
                                    radius: 3
                                    color: root.coral
                                    width: YouTube.durationSec > 0
                                           ? Math.min(parent.width, parent.width * (YouTube.positionSec / YouTube.durationSec))
                                           : 0
                                }
                            }

                            Text {
                                anchors.left: parent.left
                                anchors.bottom: parent.bottom
                                text: root.fmtSec(YouTube.positionSec)
                                color: root.mutedInk
                                font.family: root.face
                                font.pixelSize: 12
                            }
                            Text {
                                anchors.right: parent.right
                                anchors.bottom: parent.bottom
                                text: YouTube.durationSec > 0 ? root.fmtSec(YouTube.durationSec) : "LIVE"
                                color: root.mutedInk
                                font.family: root.face
                                font.pixelSize: 12
                            }
                        }

                        // Large touch transport controls
                        Row {
                            id: transportRow
                            anchors.horizontalCenter: parent.horizontalCenter
                            anchors.bottom: parent.bottom
                            spacing: 16

                            Rectangle {
                                width: 96; height: 50; radius: 14
                                color: prevHit.pressed ? root.glassHover : "#1a2634"
                                Text { anchors.centerIn: parent; text: "⏮"; color: root.ink; font.pixelSize: 20 }
                                MouseArea { id: prevHit; anchors.fill: parent; onClicked: YouTube.prevTrack() }
                            }

                            Rectangle {
                                width: 150; height: 50; radius: 14
                                color: ppHit.pressed ? "#d93b47" : root.coral
                                Text {
                                    anchors.centerIn: parent
                                    text: YouTube.paused ? "▶ Reanudar" : (YouTube.playing ? "|| Pausa" : "▶ Reproducir")
                                    color: "#ffffff"
                                    font.family: root.face
                                    font.pixelSize: 15
                                    font.bold: true
                                }
                                MouseArea { id: ppHit; anchors.fill: parent; onClicked: YouTube.togglePause() }
                            }

                            Rectangle {
                                width: 96; height: 50; radius: 14
                                color: nextHit.pressed ? root.glassHover : "#1a2634"
                                Text { anchors.centerIn: parent; text: "⏭"; color: root.ink; font.pixelSize: 20 }
                                MouseArea { id: nextHit; anchors.fill: parent; onClicked: YouTube.nextTrack() }
                            }

                            Rectangle {
                                width: 96; height: 50; radius: 14
                                color: stopHit.pressed ? root.glassHover : "#1a2634"
                                Text { anchors.centerIn: parent; text: "Detener"; color: root.mutedInk; font.family: root.face; font.pixelSize: 13; font.bold: true }
                                MouseArea { id: stopHit; anchors.fill: parent; onClicked: YouTube.stopPlayback() }
                            }
                        }
                    }
                }
            }

            // Mini-player bar in Feed tab when playing
            Rectangle {
                id: miniPlayer
                visible: root.activeTab === 0 && YouTube.currentVideoId.length > 0
                anchors.left: parent.left
                anchors.right: parent.right
                anchors.bottom: parent.bottom
                height: 54
                radius: 14
                color: "#172230"

                MouseArea {
                    anchors.fill: parent
                    onClicked: root.activeTab = 2
                }

                Row {
                    anchors.left: parent.left
                    anchors.leftMargin: 12
                    anchors.right: miniPp.left
                    anchors.rightMargin: 10
                    anchors.verticalCenter: parent.verticalCenter
                    spacing: 10

                    Rectangle {
                        width: 8
                        height: 8
                        radius: 4
                        anchors.verticalCenter: parent.verticalCenter
                        color: YouTube.paused ? root.mutedInk : root.coral
                    }
                    Text {
                        width: parent.width - 20
                        anchors.verticalCenter: parent.verticalCenter
                        elide: Text.ElideRight
                        text: YouTube.currentTitle
                        textFormat: Text.PlainText
                        color: root.ink
                        font.family: root.face
                        font.pixelSize: 14
                        font.bold: true
                    }
                }

                Rectangle {
                    id: miniPp
                    width: 86
                    height: 36
                    radius: 10
                    anchors.right: parent.right
                    anchors.rightMargin: 10
                    anchors.verticalCenter: parent.verticalCenter
                    color: root.coral
                    Text {
                        anchors.centerIn: parent
                        text: YouTube.paused ? "▶" : "||"
                        color: "#ffffff"
                        font.family: root.face
                        font.pixelSize: 15
                        font.bold: true
                    }
                    MouseArea {
                        anchors.fill: parent
                        onClicked: YouTube.togglePause()
                    }
                }
            }

            // TAB 3: Account & QR Sign-In
            Item {
                visible: root.activeTab === 3
                anchors.left: parent.left
                anchors.right: parent.right
                anchors.top: headerRow.bottom
                anchors.bottom: parent.bottom
                anchors.topMargin: 12

                Rectangle {
                    anchors.fill: parent
                    radius: 18
                    color: root.glass

                    // Signed-in summary
                    Column {
                        visible: YouTube.signedIn && !YouTube.authInProgress
                        anchors.centerIn: parent
                        width: parent.width - 80
                        spacing: 14

                        Row {
                            spacing: 10
                            Rectangle {
                                width: 12; height: 12; radius: 6
                                anchors.verticalCenter: parent.verticalCenter
                                color: "#2fb370"
                            }
                            Text {
                                text: "Sesión de YouTube activa"
                                color: root.ink
                                font.family: root.face
                                font.pixelSize: 20
                                font.bold: true
                            }
                        }

                        Text {
                            width: parent.width
                            wrapMode: Text.WordWrap
                            text: YouTube.authStatus + "\nLos tokens se guardan de forma persistente y se renuevan automáticamente."
                            color: root.mutedInk
                            font.family: root.face
                            font.pixelSize: 13
                        }

                        Row {
                            spacing: 12
                            Rectangle {
                                width: 140; height: 42; radius: 11
                                color: renewTokHit.pressed ? "#2a3e52" : "#1a2634"
                                Text { anchors.centerIn: parent; text: "Nueva sesión QR"; color: root.ink; font.family: root.face; font.pixelSize: 13; font.bold: true }
                                MouseArea { id: renewTokHit; anchors.fill: parent; onClicked: YouTube.startQrLogin() }
                            }
                            Rectangle {
                                width: 130; height: 42; radius: 11
                                color: signOutHit.pressed ? "#5c252b" : "#3a1a1f"
                                border.width: 1
                                border.color: "#8a3c46"
                                Text { anchors.centerIn: parent; text: "Cerrar sesión"; color: "#ffb8be"; font.family: root.face; font.pixelSize: 13; font.bold: true }
                                MouseArea { id: signOutHit; anchors.fill: parent; onClicked: YouTube.signOut() }
                            }
                        }
                    }

                    // QR / Device Flow view
                    Item {
                        visible: !YouTube.signedIn || YouTube.authInProgress
                        anchors.fill: parent
                        anchors.margins: 22

                        Rectangle {
                            id: qrCard
                            width: 196
                            height: 196
                            radius: 14
                            anchors.left: parent.left
                            anchors.verticalCenter: parent.verticalCenter
                            color: YouTube.qrImageUrl.length > 0 ? "#ffffff" : "#0b1017"
                            border.width: 1
                            border.color: "#1e2a38"

                            Image {
                                anchors.fill: parent
                                anchors.margins: 8
                                fillMode: Image.PreserveAspectFit
                                smooth: false
                                cache: false
                                source: YouTube.qrImageUrl
                                visible: YouTube.qrImageUrl.length > 0
                            }

                            Text {
                                anchors.centerIn: parent
                                visible: YouTube.qrImageUrl.length === 0
                                text: "QR"
                                color: root.mutedInk
                                font.family: root.face
                                font.pixelSize: 28
                                font.bold: true
                            }
                        }

                        Column {
                            anchors.left: qrCard.right
                            anchors.right: parent.right
                            anchors.verticalCenter: parent.verticalCenter
                            anchors.leftMargin: 22
                            spacing: 10

                            Text {
                                width: parent.width
                                text: YouTube.authInProgress
                                          ? "Escanea el QR con tu teléfono"
                                          : (YouTube.hasOAuthCredentials ? "Inicia sesión para evitar bloqueos" : "Configurar OAuth TV")
                                color: root.ink
                                font.family: root.face
                                font.pixelSize: 18
                                font.bold: true
                                wrapMode: Text.WordWrap
                            }

                            Text {
                                visible: YouTube.authVerificationUrl.length > 0
                                width: parent.width
                                elide: Text.ElideRight
                                text: YouTube.authVerificationUrl
                                color: root.mint
                                font.family: root.face
                                font.pixelSize: 13
                            }

                            Rectangle {
                                visible: YouTube.authUserCode.length > 0
                                width: codeTxt.implicitWidth + 28
                                height: 48
                                radius: 12
                                color: "#0b1017"
                                border.width: 1
                                border.color: "#2d9cdb"
                                Text {
                                    id: codeTxt
                                    anchors.centerIn: parent
                                    text: YouTube.authUserCode
                                    color: "#ffffff"
                                    font.family: "monospace"
                                    font.pixelSize: 24
                                    font.bold: true
                                }
                            }

                            Text {
                                width: parent.width
                                wrapMode: Text.WordWrap
                                text: YouTube.authStatus
                                color: root.mutedInk
                                font.family: root.face
                                font.pixelSize: 12
                            }

                            Row {
                                spacing: 10
                                Rectangle {
                                    width: 164; height: 40; radius: 11
                                    color: startQrHit.pressed ? "#d93b47" : root.coral
                                    Text {
                                        anchors.centerIn: parent
                                        text: YouTube.authInProgress ? "Regenerar QR" : "Generar código QR"
                                        color: "#ffffff"
                                        font.family: root.face
                                        font.pixelSize: 13
                                        font.bold: true
                                    }
                                    MouseArea {
                                        id: startQrHit
                                        anchors.fill: parent
                                        onClicked: YouTube.startQrLogin()
                                    }
                                }
                                Rectangle {
                                    visible: YouTube.authInProgress
                                    width: 100; height: 40; radius: 11
                                    color: cancelQrHit.pressed ? "#2a3e52" : "#1a2634"
                                    Text { anchors.centerIn: parent; text: "Cancelar"; color: root.ink; font.family: root.face; font.pixelSize: 13 }
                                    MouseArea { id: cancelQrHit; anchors.fill: parent; onClicked: YouTube.cancelQrLogin() }
                                }
                                Rectangle {
                                    visible: !YouTube.hasOAuthCredentials && !YouTube.authInProgress
                                    width: 120; height: 40; radius: 11
                                    color: reloadCfgHit.pressed ? "#2a3e52" : "#1a2634"
                                    Text { anchors.centerIn: parent; text: "Recargar"; color: root.ink; font.family: root.face; font.pixelSize: 13 }
                                    MouseArea { id: reloadCfgHit; anchors.fill: parent; onClicked: YouTube.reloadAuthConfig() }
                                }
                            }
                        }
                    }
                }
            }
        }

        // Fullscreen Video Overlay with Auto-Hiding Media HUD
        Rectangle {
            id: fullscreenOverlay
            anchors.fill: parent
            anchors.topMargin: -48
            color: (YouTube.playing && YouTube.videoFrameUrl.length === 0) ? "#010203" : "#000000"
            z: 50
            visible: root.fullscreen && YouTube.currentVideoId.length > 0

            Image {
                anchors.fill: parent
                fillMode: Image.PreserveAspectFit
                cache: YouTube.videoFrameUrl.length === 0
                source: YouTube.videoFrameUrl || YouTube.currentThumb || ""
                visible: status === Image.Ready && !(YouTube.playing && YouTube.videoFrameUrl.length === 0)
            }

            MouseArea {
                anchors.fill: parent
                onClicked: {
                    if (root.hudVisible) {
                        root.hudVisible = false
                    } else {
                        root.showHud()
                    }
                }
            }

            // Top HUD
            Rectangle {
                anchors.left: parent.left
                anchors.right: parent.right
                anchors.top: parent.top
                height: 54
                color: "#cc0b1017"
                visible: root.hudVisible

                MouseArea { anchors.fill: parent }

                Column {
                    anchors.left: parent.left
                    anchors.leftMargin: 18
                    anchors.right: exitFsBtn.left
                    anchors.rightMargin: 12
                    anchors.verticalCenter: parent.verticalCenter
                    spacing: 2

                    Text {
                        width: parent.width
                        elide: Text.ElideRight
                        text: YouTube.currentTitle
                        textFormat: Text.PlainText
                        color: "#ffffff"
                        font.family: root.face
                        font.pixelSize: 15
                        font.bold: true
                    }
                    Text {
                        width: parent.width
                        elide: Text.ElideRight
                        text: YouTube.currentChannel
                        textFormat: Text.PlainText
                        color: root.mutedInk
                        font.family: root.face
                        font.pixelSize: 12
                    }
                }

                Rectangle {
                    id: exitFsBtn
                    width: 84
                    height: 34
                    radius: 10
                    anchors.right: parent.right
                    anchors.rightMargin: 16
                    anchors.verticalCenter: parent.verticalCenter
                    color: exitFsHit.pressed ? "#2a3e52" : "#1a2634"
                    Text {
                        anchors.centerIn: parent
                        text: "Salir"
                        color: "#ffffff"
                        font.family: root.face
                        font.pixelSize: 13
                        font.bold: true
                    }
                    MouseArea {
                        id: exitFsHit
                        anchors.fill: parent
                        onClicked: {
                            YouTube.stopPlayback()
                            root.fullscreen = false
                            root.activeTab = 0
                        }
                    }
                }
            }

            // Bottom HUD
            Rectangle {
                anchors.left: parent.left
                anchors.right: parent.right
                anchors.bottom: parent.bottom
                height: 96
                color: "#cc0b1017"
                visible: root.hudVisible

                MouseArea { anchors.fill: parent }

                Column {
                    anchors.fill: parent
                    anchors.leftMargin: 18
                    anchors.rightMargin: 18
                    anchors.topMargin: 10
                    anchors.bottomMargin: 10
                    spacing: 10

                    Item {
                        width: parent.width
                        height: 22
                        Rectangle {
                            anchors.left: parent.left
                            anchors.right: parent.right
                            anchors.top: parent.top
                            height: 5
                            radius: 3
                            color: "#2a3848"
                            Rectangle {
                                height: parent.height
                                radius: 3
                                color: root.coral
                                width: YouTube.durationSec > 0
                                       ? Math.min(parent.width, parent.width * (YouTube.positionSec / YouTube.durationSec))
                                       : 0
                            }
                        }
                        Text {
                            anchors.left: parent.left
                            anchors.bottom: parent.bottom
                            text: root.fmtSec(YouTube.positionSec)
                            color: root.ink
                            font.family: root.face
                            font.pixelSize: 11
                        }
                        Text {
                            anchors.right: parent.right
                            anchors.bottom: parent.bottom
                            text: YouTube.durationSec > 0 ? root.fmtSec(YouTube.durationSec) : "LIVE"
                            color: root.ink
                            font.family: root.face
                            font.pixelSize: 11
                        }
                    }

                    Row {
                        anchors.horizontalCenter: parent.horizontalCenter
                        spacing: 14

                        Rectangle {
                            width: 96; height: 42; radius: 12
                            color: fsPrevHit.pressed ? root.glassHover : "#1a2634"
                            Text { anchors.centerIn: parent; text: "⏮"; color: root.ink; font.pixelSize: 18 }
                            MouseArea { id: fsPrevHit; anchors.fill: parent; onClicked: { root.showHud(); YouTube.prevTrack() } }
                        }
                        Rectangle {
                            width: 150; height: 42; radius: 12
                            color: fsPpHit.pressed ? "#d93b47" : root.coral
                            Text {
                                anchors.centerIn: parent
                                text: YouTube.paused ? "▶ Reanudar" : (YouTube.playing ? "|| Pausa" : "▶ Reproducir")
                                color: "#ffffff"
                                font.family: root.face
                                font.pixelSize: 14
                                font.bold: true
                            }
                            MouseArea { id: fsPpHit; anchors.fill: parent; onClicked: { root.showHud(); YouTube.togglePause() } }
                        }
                        Rectangle {
                            width: 96; height: 42; radius: 12
                            color: fsNextHit.pressed ? root.glassHover : "#1a2634"
                            Text { anchors.centerIn: parent; text: "⏭"; color: root.ink; font.pixelSize: 18 }
                            MouseArea { id: fsNextHit; anchors.fill: parent; onClicked: { root.showHud(); YouTube.nextTrack() } }
                        }
                        Rectangle {
                            width: 96; height: 42; radius: 12
                            color: fsStopHit.pressed ? root.glassHover : "#1a2634"
                            Text { anchors.centerIn: parent; text: "Detener"; color: root.mutedInk; font.family: root.face; font.pixelSize: 13; font.bold: true }
                            MouseArea {
                                id: fsStopHit
                                anchors.fill: parent
                                onClicked: {
                                    YouTube.stopPlayback()
                                    root.fullscreen = false
                                }
                            }
                        }
                    }
                }
            }
        }
    }

    Rectangle {
        anchors.fill: parent
        z: 200
        color: "#aa060a10"
        visible: root.errorDialogVisible

        MouseArea { anchors.fill: parent }

        Rectangle {
            width: 440
            height: 190
            radius: 16
            anchors.centerIn: parent
            color: "#121b26"
            border.width: 1
            border.color: "#2b3b4e"

            Column {
                anchors.fill: parent
                anchors.margins: 22
                spacing: 12

                Text {
                    text: "No se pudo reproducir"
                    color: root.coral
                    font.family: root.face
                    font.pixelSize: 17
                    font.bold: true
                }

                Text {
                    width: parent.width
                    height: 68
                    text: root.errorDialogText
                    color: root.ink
                    font.family: root.face
                    font.pixelSize: 14
                    wrapMode: Text.WordWrap
                    elide: Text.ElideRight
                }

                Rectangle {
                    width: 132
                    height: 40
                    radius: 10
                    anchors.right: parent.right
                    color: errOkHit.pressed ? "#d93b47" : root.coral
                    Text {
                        anchors.centerIn: parent
                        text: "Aceptar"
                        color: "#ffffff"
                        font.family: root.face
                        font.pixelSize: 14
                        font.bold: true
                    }
                    MouseArea {
                        id: errOkHit
                        anchors.fill: parent
                        onClicked: root.errorDialogVisible = false
                    }
                }
            }
        }
    }
}
