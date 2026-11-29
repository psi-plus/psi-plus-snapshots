-- Ephemeral loopback-only test server. Never use this configuration in production.
prosody_user = os.getenv("USER")
data_path = assert(os.getenv("PROSODY_DATA_DIR"))
pidfile = assert(os.getenv("PROSODY_PID_FILE"))
allow_registration = false
authentication = "internal_hashed"
storage = "internal"
c2s_interfaces = { "127.0.0.1" }
c2s_ports = { 5222 }
c2s_require_encryption = false
allow_unencrypted_plain_auth = true
modules_enabled = {
    "roster";
    "saslauth";
    "disco";
    "ping";
    "pep";
    "carbons";
    "mam";
}
modules_disabled = { "tls"; "s2s"; }
default_archive_policy = true
archive_expires_after = "never"
log = { info = "*console"; }
VirtualHost "localhost"
