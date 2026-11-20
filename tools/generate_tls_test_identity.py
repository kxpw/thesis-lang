#!/usr/bin/env python3
"""Regenerate public test-only P-256 identities with strict X.509 extensions.

Development utility; requires cryptography, which is not a runtime/build
dependency. Generated private keys are deliberately public test fixtures.
"""
from __future__ import annotations
import argparse
import datetime
import ipaddress
from pathlib import Path
from cryptography import x509
from cryptography.hazmat.primitives import hashes, serialization
from cryptography.hazmat.primitives.asymmetric import ec
from cryptography.x509.oid import ExtendedKeyUsageOID, NameOID


def main() -> int:
    """Write a test CA, localhost identity, and independent rejection controls."""
    root = Path(__file__).resolve().parent.parent
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--output", type=Path, default=root / "cpp/fixtures/tls")
    args = parser.parse_args()
    args.output.mkdir(parents=True, exist_ok=True)
    start = datetime.datetime(2024, 1, 1, tzinfo=datetime.timezone.utc)
    end = datetime.datetime(2040, 1, 1, tzinfo=datetime.timezone.utc)
    ca_key = ec.generate_private_key(ec.SECP256R1())
    key = ec.generate_private_key(ec.SECP256R1())
    subject = x509.Name([x509.NameAttribute(NameOID.COMMON_NAME, "Thesis Service Test CA")])
    ski = x509.SubjectKeyIdentifier.from_public_key(ca_key.public_key())
    ca = (x509.CertificateBuilder().subject_name(subject).issuer_name(subject)
          .public_key(ca_key.public_key()).serial_number(x509.random_serial_number())
          .not_valid_before(start).not_valid_after(end)
          .add_extension(x509.BasicConstraints(ca=True, path_length=0), critical=True)
          .add_extension(x509.KeyUsage(digital_signature=False, content_commitment=False,
              key_encipherment=False, data_encipherment=False, key_agreement=False,
              key_cert_sign=True, crl_sign=True, encipher_only=False, decipher_only=False), critical=True)
          .add_extension(ski, critical=False)
          .add_extension(x509.AuthorityKeyIdentifier.from_issuer_subject_key_identifier(ski), critical=False)
          .sign(ca_key, hashes.SHA256()))

    def leaf(begin: datetime.datetime, finish: datetime.datetime) -> x509.Certificate:
        return (x509.CertificateBuilder()
                .subject_name(x509.Name([x509.NameAttribute(NameOID.COMMON_NAME, "localhost")]))
                .issuer_name(ca.subject).public_key(key.public_key()).serial_number(x509.random_serial_number())
                .not_valid_before(begin).not_valid_after(finish)
                .add_extension(x509.BasicConstraints(ca=False, path_length=None), critical=True)
                .add_extension(x509.KeyUsage(digital_signature=True, content_commitment=False,
                    key_encipherment=False, data_encipherment=False, key_agreement=False,
                    key_cert_sign=False, crl_sign=False, encipher_only=False, decipher_only=False), critical=True)
                .add_extension(x509.ExtendedKeyUsage([ExtendedKeyUsageOID.SERVER_AUTH]), critical=False)
                .add_extension(x509.SubjectAlternativeName([x509.DNSName("localhost"),
                    x509.IPAddress(ipaddress.ip_address("127.0.0.1"))]), critical=False)
                .add_extension(x509.SubjectKeyIdentifier.from_public_key(key.public_key()), critical=False)
                .add_extension(x509.AuthorityKeyIdentifier.from_issuer_subject_key_identifier(ski), critical=False)
                .sign(ca_key, hashes.SHA256()))

    (args.output / "service-ca.pem").write_bytes(ca.public_bytes(serialization.Encoding.PEM))
    (args.output / "service-cert.pem").write_bytes(leaf(start, end).public_bytes(serialization.Encoding.PEM))
    (args.output / "service-key.pem").write_bytes(key.private_bytes(serialization.Encoding.PEM,
        serialization.PrivateFormat.TraditionalOpenSSL, serialization.NoEncryption()))
    expired_start = datetime.datetime(2020, 1, 1, tzinfo=datetime.timezone.utc)
    expired_end = datetime.datetime(2021, 1, 1, tzinfo=datetime.timezone.utc)
    (args.output / "service-expired-cert.pem").write_bytes(leaf(expired_start, expired_end).public_bytes(serialization.Encoding.PEM))
    other_key = ec.generate_private_key(ec.SECP256R1())
    (args.output / "service-wrong-key.pem").write_bytes(other_key.private_bytes(serialization.Encoding.PEM,
        serialization.PrivateFormat.TraditionalOpenSSL, serialization.NoEncryption()))
    other_subject = x509.Name([x509.NameAttribute(NameOID.COMMON_NAME, "Other Test CA")])
    other = (x509.CertificateBuilder().subject_name(other_subject).issuer_name(other_subject)
             .public_key(other_key.public_key()).serial_number(x509.random_serial_number())
             .not_valid_before(start).not_valid_after(end)
             .add_extension(x509.BasicConstraints(ca=True, path_length=0), critical=True)
             .sign(other_key, hashes.SHA256()))
    (args.output / "service-wrong-ca.pem").write_bytes(other.public_bytes(serialization.Encoding.PEM))
    print(f"Regenerated public test identities: {args.output.resolve()}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
