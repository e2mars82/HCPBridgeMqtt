# Isolated checks

These checks do not build ESP32 firmware or contact real devices.

## Scheduling and solar calculations

Build `test_schedule.cpp` with a host C++11 compiler and run the resulting PC executable. It checks reference solar times, polar day/night, leap dates, UTC/date boundaries, offsets over midnight, worker delays, clock corrections, deduplication and daylight-saving gaps/folds. The host DST tests use US libc rules; the firmware's selected POSIX zone supplies its actual transition dates.

## Browser regression

With Node.js, Playwright and Microsoft Edge installed, run from the repository root:

```sh
node tests/webui-multi-wled.cjs
```

If Playwright is outside Node's module path, set `PLAYWRIGHT_MODULE` to its module directory. Every browser request is intercepted. The test checks old-config migration, device targeting, field discovery/result ownership, persistence after reload, time/solar settings and validation, device deletion protection and English translations. Unexpected endpoints fail the test; it sends no physical door or WLED commands.

The demonstration program `HCPBridgeESP32/examples/multi-wled-sun-time.json` is disabled and uses example addresses and a Berlin location.
