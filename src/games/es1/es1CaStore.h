#pragma once

/*
 * The cabinet OS's CA store, /etc/ssl/certs/.
 *
 * libcurl on the cabinet uses it when a request names no CA file (WMMT4's
 * Mucha does this). kittentools has no image of the cabinet OS, so the store
 * is served from kitten/rootfs/etc/ssl/certs/ in the game folder, which the
 * operator or player fills. A missing folder or file fails as it would on a
 * cabinet without that certificate.
 *
 * At startup each certificate's OpenSSL 0.9.8 subject hash is compared with
 * its file name, and a wrong name is reported with the right one. Files are
 * never changed.
 */
void es1_map_ca_store(void);
