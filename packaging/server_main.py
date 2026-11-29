"""Punto de entrada del motor dentro de la app empaquetada."""
import os
from sbt.server import serve

if __name__ == "__main__":
    port = int(os.environ.get("SBT_PORT", "8890"))
    serve(port=port)
