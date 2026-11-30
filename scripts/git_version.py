# Lager src/git_version.h med Git-hashen til koden som bygges.
#
# PlatformIO kjører dette før hvert bygg (extra_scripts i platformio.ini).
# ESP-IDFs egen "git describe" brukes ikke. Den kjører bare sammen med CMake, og
# PlatformIO kjører ikke alltid CMake på nytt etter en ny commit.
#
# NB: "-dirty" oppdager ikke nye filer som Git ikke sporer.

import subprocess
from pathlib import Path

Import("env")  # noqa: F821 - kommer fra PlatformIO

project_dir = Path(env.subst("$PROJECT_DIR"))  # noqa: F821
header_file = project_dir / "src" / "git_version.h"


def read_git_version():
    # BESKYTTER MOT: Git mangler, eller mappen er ikke et Git-repo.
    # UTEN DETTE:    Bygget stopper, eller firmwaren får en gammel hash.
    try:
        result = subprocess.run(
            ["git", "describe", "--always", "--dirty", "--abbrev=12"],
            cwd=project_dir,
            capture_output=True,
            text=True,
            check=True,
        )
        return result.stdout.strip()
    except (OSError, subprocess.CalledProcessError) as error:
        print(f"ADVARSEL: Fant ikke Git-versjonen ({error}). Firmwaren viser 'unknown'.")
        return "unknown"


new_content = (
    "// Laget av scripts/git_version.py. Ikke endre filen.\n"
    "#pragma once\n"
    f'#define GIT_VERSION "{read_git_version()}"\n'
)

# Skriv bare ved endring. Ellers bygges filene som bruker headeren på nytt hver gang.
if not header_file.exists() or header_file.read_text(encoding="utf-8") != new_content:
    header_file.write_text(new_content, encoding="utf-8")
