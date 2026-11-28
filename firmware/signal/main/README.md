# main: device composition root

Initializes NVS and Recovery, starts `app_net` (Wi-Fi + HTTP poll) with the
`LAPTOP_IP` / `WIFI_SSID` / `WIFI_PASSWORD` constants at the top of `main.c`, then
starts `app_audio` (Mosaico mic/speaker <-> laptop bridge over UDP 5005/5006), then
loads the UI bundle, prepares the display, starts GSP and attaches `app_signal`
with a fetch adapter that copies `app_net`'s latest reading.

Private dependencies: `app_audio`, `app_display`, `app_net`, `app_signal`, Iris, Recovery,
bundle loading, screen mirroring, NVS and logging. Central dependency pins live in
`idf_component.yml`. A networking or audio start failure is logged and the UI still runs
(showing "Connecting…"). Bundle or display failure leaves Recovery reachable.
