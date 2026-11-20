#!/usr/bin/env python3
"""Regression checks for service builtin error shapes and entropy effects."""
from __future__ import annotations
import argparse
from pathlib import Path
import subprocess


def main() -> int:
    """Compile malformed, unused-generic, shadowed, and valid error definitions."""
    root = Path(__file__).resolve().parent.parent
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--thesis", type=Path, default=root / "cpp/build/bin/thesis.exe")
    args = parser.parse_args()
    scratch = root / ".scratch/service-language-regressions"
    scratch.mkdir(parents=True, exist_ok=True)
    compression = ["InvalidData", "OutputLimit", "InvalidLevel", "OutOfMemory", "InvalidState", "Truncated", "TrailingData"]
    crypto = ["InvalidKey", "InvalidNonce", "Authentication", "InvalidInput", "ResourceLimit", "OutOfMemory", "InvalidState"]
    cases: list[tuple[str, str, str | None]] = []
    for enum, variants, call in [
        ("CompressionError", compression, 'gzip_compress(text_bytes("abc"), 3)'),
        ("CryptoError", crypto, 'crypto_sha256(text_bytes("abc"))'),
    ]:
        for generic in [False, True]:
            function = 'fn bad<T>(ignored: T) -> Int' if generic else 'fn bad() -> Int'
            body = function + '\n  intent "Check error shape before emission."\n  let result = ' + call + '\n  otherwise → 0\n'
            for mutation in ["missing", "field", "generic_enum"]:
                names = variants[:1] if mutation == "missing" else variants
                declaration = 'enum ' + enum + ('<T>' if mutation == "generic_enum" else '') + '\n'
                for i, name in enumerate(names):
                    declaration += '  ' + name + ('(details: Text)' if mutation == "field" and i == 0 else '') + '\n'
                cases.append((enum + '-' + mutation + ('-unused-generic' if generic else ''), declaration + '\n' + body, 'T0414'))
        declaration = 'enum ' + enum + '\n' + ''.join('  ' + name + '\n' for name in reversed(variants))
        cases.append((enum + '-reordered-valid', declaration + '\nfn good() -> Int\n  intent "Valid custom shape."\n  let result = ' + call + '\n  otherwise → 0\n', None))
    cases.append(('unused-generic-entropy', 'fn bad<T>(ignored: T) -> Int\n  intent "Entropy requires authorization."\n  let result = crypto_random_bytes(fake_foreign(), 1)\n  otherwise → 0\n', 'T0462'))
    cases.append(('user-function-shadowing', 'fn crypto_sha256(x: Int) -> Int\n  intent "User function keeps its own signature."\n  otherwise → x\n\nfn good() -> Int\n  intent "Call the user-defined function."\n  otherwise → crypto_sha256(1)\n', None))
    cases.append(('closure-shadowing', 'fn good() -> Int\n  intent "Local callable shadows a builtin."\n  let crypto_sha256 = |x: Int| → x\n  otherwise → crypto_sha256(1)\n', None))
    module = scratch / 'modules'
    module.mkdir(exist_ok=True)
    source = 'pub enum CompressionError\n' + ''.join('  ' + name + '\n' for name in reversed(compression))
    source += '\npub fn value() -> Result<Bytes, CompressionError>\n  intent "Valid imported custom error shape."\n  otherwise → gzip_compress(text_bytes("abc"), 3)\n'
    (module / 'codec.ths').write_text(source, encoding='utf-8', newline='\n')
    cases.append(('valid-custom-error-import', 'import modules/codec as codec\n\nfn good() -> Bool\n  intent "Canonical error identity survives imports."\n  otherwise → match codec.value()\n    Result.Ok(_) → true\n    Result.Err(_) → false\n', None))
    for name, source, expected in cases:
        target = scratch / (name + '.ths')
        target.write_text(source, encoding='utf-8', newline='\n')
        result = subprocess.run([str(args.thesis.resolve()), '--error-format=short', 'check', str(target)],
                                capture_output=True, text=True, encoding='utf-8', errors='replace', timeout=30)
        output = result.stdout + result.stderr
        if (expected is None and result.returncode != 0) or (expected is not None and (result.returncode == 0 or expected not in output)):
            raise AssertionError(f'{name}: exit={result.returncode}, expected={expected}\n{output}')
    print(f'Service language regressions passed: {len(cases)} cases')
    return 0


if __name__ == '__main__':
    raise SystemExit(main())
