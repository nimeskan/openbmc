FILESEXTRAPATHS:prepend := "${THISDIR}/${PN}:"

# Link the board's own hwmon sensors to the chassis, so that Redfish and the
# web UI list them.
PACKAGECONFIG:append:evb-am62 = " associations"
SRC_URI:append:evb-am62 = " file://associations.json"

do_install:append:evb-am62() {
    install -d ${D}${base_datadir}
    install -m 0644 ${UNPACKDIR}/associations.json ${D}${base_datadir}/associations.json
}
