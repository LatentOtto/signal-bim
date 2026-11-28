# app_net

Device-only network service: Wi-Fi STA with automatic reconnect, then an
`esp_http_client` GET of `config.url` every `config.poll_ms`, parsed with cJSON
(`seq`, `sign`, `phrase`, `conf`, `level`).

- Single instance, started once from task context after `nvs_flash_init()`; lives until reboot.
- The poll task is the only writer; `app_net_read()` copies the latest value under a mutex
  and is safe from any task.
- `online` becomes false after 3 consecutive failed/unparseable requests (~1 s).
- Responses larger than 512 bytes are rejected.

Dependencies: `esp_wifi`, `esp_netif`, `esp_event`, `esp_http_client`, `espressif/cjson`.
