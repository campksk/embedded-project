"""Generate a local C++ header from trusted CA PEM files; never embeds secrets."""
import argparse
from pathlib import Path
import ssl
import re


def read_ca(path):
    if not path:
        return ""
    data = Path(path).read_text(encoding="utf-8-sig").strip()
    certs = re.findall(r"-----BEGIN CERTIFICATE-----\s+[A-Za-z0-9+/=\s]+?-----END CERTIFICATE-----", data)
    if not certs or re.sub(r"-----BEGIN CERTIFICATE-----\s+[A-Za-z0-9+/=\s]+?-----END CERTIFICATE-----", "", data).strip():
        raise ValueError("Expected PEM certificate(s) only, not keys or binary DER")
    pem = "\n".join(certs) + "\n"
    ssl.SSLContext(ssl.PROTOCOL_TLS_CLIENT).load_verify_locations(cadata=pem)
    return pem


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--mqtt", required=True, help="EMQX CA PEM from deployment Overview")
    parser.add_argument("--discord", help="Trusted root CA PEM for discord.com (optional)")
    args = parser.parse_args()
    mqtt, discord = read_ca(args.mqtt), read_ca(args.discord)
    out = Path(__file__).resolve().parents[1] / "include" / "cloud_ca_local.h"
    out.write_text('#pragma once\n' +
                   f'static const char MQTT_ROOT_CA[] = R"PEM({mqtt})PEM";\n' +
                   f'static const char DISCORD_ROOT_CA[] = R"PEM({discord})PEM";\n', encoding="ascii")
    print("Generated:", out)
    if not discord:
        print("Discord notifications disabled until its trusted CA is supplied.")

if __name__ == "__main__":
    main()
