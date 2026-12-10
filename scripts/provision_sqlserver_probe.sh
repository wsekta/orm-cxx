#!/usr/bin/env bash
set -euo pipefail
: "${GITHUB_ENV:?Set GITHUB_ENV to write the probe connection settings}"

container=orm-cxx-sqlserver-probe
image=mcr.microsoft.com/mssql/server:2022-CU23-ubuntu-22.04@sha256:0ec7739e1c5ec2f57861facbe1f2b74f1d3e147c7c97edf91eeea920c5944d9c
database=orm_cxx_probe
port=1433
host=127.0.0.1
network_options=(--publish "127.0.0.1:$port:1433")
if [ -n "${ORM_CXX_SQLSERVER_DOCKER_NETWORK:-}" ]; then
    network_options=(--network "$ORM_CXX_SQLSERVER_DOCKER_NETWORK")
    host="$container"
fi
export MSSQL_SA_PASSWORD="Aa1!$(openssl rand -hex 16)"
export SQLCMDPASSWORD="$MSSQL_SA_PASSWORD"
printf '::add-mask::%s\n' "$MSSQL_SA_PASSWORD"

docker run --detach --name "$container" "${network_options[@]}" \
    --env ACCEPT_EULA=Y --env MSSQL_PID=Developer \
    --env MSSQL_SA_PASSWORD --env SQLCMDPASSWORD "$image"
docker image inspect --format '{{join .RepoDigests ", "}}' "$image"

sqlcmd=(docker exec "$container" /opt/mssql-tools18/bin/sqlcmd
        -S tcp:127.0.0.1,1433 -U sa -C -b -l 3)
ready=false
for _ in {1..40}; do
    if "${sqlcmd[@]}" -Q 'SET NOCOUNT ON; SELECT 1;' >/dev/null 2>&1; then
        ready=true
        break
    fi
    if [ "$(docker inspect --format '{{.State.Running}}' "$container")" != true ]; then
        break
    fi
    sleep 2
done
if [ "$ready" != true ]; then
    docker logs --tail 60 "$container" >&2
    echo 'SQL Server 2022 did not accept a SQL login over TCP.' >&2
    exit 1
fi

"${sqlcmd[@]}" -Q "CREATE DATABASE [$database] COLLATE Latin1_General_100_CI_AS_SC;"
"${sqlcmd[@]}" -d "$database" -Q "SET NOCOUNT ON; SELECT CONVERT(varchar(32), SERVERPROPERTY('ProductVersion'));"
{
    printf 'ORM_CXX_SQLSERVER_HOST=%s\n' "$host"
    printf 'ORM_CXX_SQLSERVER_PORT=%s\n' "$port"
    printf 'ORM_CXX_SQLSERVER_DATABASE=%s\n' "$database"
    printf 'ORM_CXX_SQLSERVER_USER=sa\n'
    printf 'ORM_CXX_SQLSERVER_PASSWORD=%s\n' "$MSSQL_SA_PASSWORD"
    printf 'ORM_CXX_SQLSERVER_TRUST_SERVER_CERTIFICATE=1\n'
} >> "$GITHUB_ENV"
