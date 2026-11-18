import io
import os
import subprocess
import sys

here = r"F:\wt\3.5\specs\benchmark\reference\python\wc-lines"
src = io.open(os.path.join(here, "main.py"), encoding="utf-8").read()
body = src[src.find('def main(argv'):]
print(repr(body))
