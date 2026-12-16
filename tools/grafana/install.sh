#!/bin/bash
# Install the raumklima data source and dashboard into the local Grafana (Homebrew) by file
# provisioning: no Grafana password or API token is necessary.
#   - writes <provisioning>/datasources/raumklima.yaml: Graphite, http://127.0.0.1:8081
#     (carbonapi from tools/receivers/start.sh api)
#   - writes <provisioning>/dashboards/raumklima.yaml: loads tools/grafana/dashboards/*.json
#     of this repository (changes in the repository show in Grafana after 30 s)
#   - sets [paths] provisioning in grafana.ini if it is not set (first time only), then
#     restart Grafana: brew services restart grafana
# Usage: tools/grafana/install.sh
# Overrides: GRAFANA_INI, GRAFANA_PROVISIONING
set -eu

HERE="$(cd "$(dirname "$0")" && pwd)"                                   # tools/grafana
INI="${GRAFANA_INI:-/opt/homebrew/etc/grafana/grafana.ini}"
PROV="${GRAFANA_PROVISIONING:-/opt/homebrew/etc/grafana/provisioning}"  # survives brew upgrade

[ -f "$INI" ] || { echo "grafana.ini not found: $INI (set GRAFANA_INI)"; exit 1; }
mkdir -p "$PROV/datasources" "$PROV/dashboards" "$PROV/plugins" "$PROV/alerting"

cat >"$PROV/datasources/raumklima.yaml" <<YAML
# written by raumklima tools/grafana/install.sh
apiVersion: 1
datasources:
  - name: raumklima-graphite
    uid: raumklima-graphite        # the dashboard refers to this uid
    type: graphite
    access: proxy                  # Grafana server reads carbonapi, not the browser
    url: http://127.0.0.1:8081     # carbonapi, tools/receivers/carbonapi.yaml.in
    jsonData:
      graphiteVersion: "1.1"
    editable: false
YAML

cat >"$PROV/dashboards/raumklima.yaml" <<YAML
# written by raumklima tools/grafana/install.sh
apiVersion: 1
providers:
  - name: raumklima
    folder: raumklima
    type: file
    disableDeletion: true
    allowUiUpdates: true           # edit in the UI, then export the JSON into the repository
    updateIntervalSeconds: 30
    options:
      path: $HERE/dashboards
YAML

# [paths] provisioning: set it once; a value that is there already is not changed
if grep -Eq '^[[:space:]]*provisioning[[:space:]]*=' "$INI"; then
    echo "grafana.ini has a provisioning path already:"
    grep -E '^[[:space:]]*provisioning[[:space:]]*=' "$INI"
else
    cp -p "$INI" "$INI.before-raumklima"
    # insert after the [paths] header (BSD sed: a\ with a literal newline)
    sed -i '' "/^\[paths\]/a\\
provisioning = $PROV
" "$INI"
    echo "grafana.ini: provisioning = $PROV (backup: $INI.before-raumklima)"
fi
echo "next: brew services restart grafana"
