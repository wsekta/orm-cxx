#!/usr/bin/env bash
set -euo pipefail

# Microsoft publishes Driver 18 for both the Ubuntu host and Debian GCC job container.
source /etc/os-release
case "$ID" in
    ubuntu|debian) ;;
    *) echo "Unsupported SQL Server driver provisioning system: $ID" >&2; exit 1 ;;
esac
elevate=()
if [ "$(id -u)" != 0 ]; then
    elevate=(sudo)
fi
repo_file=$(mktemp --suffix=.deb)
trap 'rm -f -- "$repo_file"' EXIT
curl --fail --silent --show-error --location \
    "https://packages.microsoft.com/config/$ID/$VERSION_ID/packages-microsoft-prod.deb" \
    --output "$repo_file"
"${elevate[@]}" dpkg -i "$repo_file"
"${elevate[@]}" apt-get update
"${elevate[@]}" env ACCEPT_EULA=Y apt-get install --no-install-recommends --yes msodbcsql18 odbcinst
dpkg-query -W msodbcsql18 unixodbc
odbcinst -q -d -n 'ODBC Driver 18 for SQL Server'
if [ -n "${GITHUB_ENV:-}" ]; then
    echo 'ODBCSYSINI=/etc' >> "$GITHUB_ENV"
fi
