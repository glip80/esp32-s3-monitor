"""The build context must never carry keys, secrets or the test suite."""

import pathlib

DOCKERIGNORE = pathlib.Path(__file__).resolve().parents[1] / ".dockerignore"

REQUIRED = {
    "certs/",
    "certs-dev/",
    ".env",
    ".venv/",
    ".pytest_cache/",
    "tests/",
    ".git",
    "__pycache__/",
    "*.pyc",
}


def _entries() -> set[str]:
    lines = DOCKERIGNORE.read_text().splitlines()
    return {
        line.strip()
        for line in lines
        if line.strip() and not line.lstrip().startswith("#")
    }


def test_dockerignore_excludes_keys_secrets_and_tests():
    assert DOCKERIGNORE.is_file()
    assert REQUIRED <= _entries()
