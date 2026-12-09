// Galaxy Tab S7+: AirDrop in the system tray, next to Wi-Fi and Bluetooth.
// Front end for /usr/local/bin/gts7-airdrop (Owly).
import QtQuick
import QtQuick.Layouts
import org.kde.plasma.plasmoid
import org.kde.plasma.core as PlasmaCore
import org.kde.plasma.components as PlasmaComponents3
import org.kde.plasma.extras as PlasmaExtras
import org.kde.plasma.plasma5support as P5Support
import org.kde.kirigami as Kirigami

PlasmoidItem {
    id: root

    readonly property string tool: "/usr/local/bin/gts7-airdrop"
    property string mode: ""                     // "", "receive" or "send"
    readonly property bool on: mode !== ""

    Plasmoid.icon: on ? "document-share" : "document-share-symbolic"
    Plasmoid.status: PlasmaCore.Types.ActiveStatus
    toolTipMainText: "AirDrop"
    toolTipSubText: mode === "receive" ? "Visible as “Galaxy Tab” – Wi-Fi is off"
                  : mode === "send" ? "Sending – Wi-Fi is off"
                  : "Off"

    P5Support.DataSource {
        id: exec
        engine: "executable"
        connectedSources: []
        onNewData: (source, data) => {
            if (source === root.tool + " status")
                root.mode = (data["stdout"] || "").trim()
            disconnectSource(source)
        }
        function run(cmd) { connectSource(cmd) }
    }

    // start detached so a session survives the popup closing
    function start(args) {
        exec.run("setsid -f " + root.tool + " " + args)
        statusTimer.restart()
    }

    Timer {
        id: statusTimer
        interval: 1500; running: true; repeat: true; triggeredOnStart: true
        onTriggered: exec.run(root.tool + " status")
    }

    fullRepresentation: PlasmaExtras.Representation {
        Layout.preferredWidth: Kirigami.Units.gridUnit * 20
        Layout.preferredHeight: content.implicitHeight + Kirigami.Units.largeSpacing * 2
        collapseMarginsHint: true

        ColumnLayout {
            id: content
            anchors.fill: parent
            anchors.margins: Kirigami.Units.largeSpacing
            spacing: Kirigami.Units.largeSpacing

            Kirigami.Heading {
                level: 2
                text: "AirDrop"
            }
            PlasmaComponents3.Label {
                Layout.fillWidth: true
                wrapMode: Text.WordWrap
                text: "Share files with nearby iPhones, iPads and Macs."
            }

            RowLayout {
                Layout.fillWidth: true
                PlasmaComponents3.Switch {
                    id: receiveSwitch
                    Layout.fillWidth: true
                    text: "Receive (visible as “Galaxy Tab”)"
                    checked: root.mode === "receive"
                    enabled: root.mode !== "send"
                    onToggled: checked ? root.start("receive --minutes " + minutes.currentValue)
                                       : exec.run(root.tool + " stop")
                }
            }
            RowLayout {
                enabled: !root.on
                PlasmaComponents3.Label { text: "Visible for" }
                PlasmaComponents3.ComboBox {
                    id: minutes
                    textRole: "text"
                    valueRole: "value"
                    model: [ { text: "1 minute", value: 1 }, { text: "3 minutes", value: 3 },
                             { text: "10 minutes", value: 10 } ]
                    currentIndex: 1
                }
            }

            PlasmaComponents3.Button {
                Layout.fillWidth: true
                icon.name: "document-send"
                text: root.mode === "send" ? "Sending…" : "Send a file…"
                enabled: !root.on
                onClicked: { root.start("send"); root.expanded = false }
            }
            PlasmaComponents3.Button {
                Layout.fillWidth: true
                visible: root.on
                icon.name: "process-stop"
                text: "Stop AirDrop"
                onClicked: exec.run(root.tool + " stop")
            }

            PlasmaComponents3.Label {
                Layout.fillWidth: true
                wrapMode: Text.WordWrap
                opacity: 0.7
                font: Kirigami.Theme.smallFont
                text: "Wi-Fi is off while AirDrop is on and comes back by itself afterwards."
            }
        }
    }
}
