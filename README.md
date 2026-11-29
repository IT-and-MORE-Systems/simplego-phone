<p align="center"><img src=".github/assets/simplego_phone_banner.png" alt="SimpleGo Phone" width="100%"></p>

<h1 align="center">SimpleGo Phone</h1>

<p align="center">
  <strong>Our own phone for the SimpleGo suite, built on an ESP32-P4 with a touchscreen.</strong>
</p>

<p align="center">
  <a href="LICENSE"><img src="https://img.shields.io/badge/License-AGPL--3.0-blue.svg" alt="License"></a>
  <a href="#status"><img src="https://img.shields.io/badge/platform-ESP32--P4-lightgrey.svg" alt="Platform"></a>
  <a href="https://simplego.dev"><img src="https://img.shields.io/badge/web-simplego.dev-blue.svg" alt="Website"></a>
</p>

---

## What it is

SimpleGo Phone runs the SimpleGo messenger protocol on dedicated hardware, like the SimpleGo hardware client. It adds a touchscreen and the GO button, so private messaging works on a device of its own: no smartphone, no app store, no phone number.

---

## The SimpleGo security suite

SimpleGo is one suite of parts that work together. Every part is open source.

| Part | Repository | What it does |
|:-----|:-----------|:-------------|
| SimpleGo Messenger | [simplego-messenger](https://github.com/IT-and-MORE-Systems/simplego-messenger) | The messenger on the phone, today on a Pixel with GrapheneOS; the iPhone app is in preparation |
| SimpleGo Desktop | [simplego-messenger/desktop](https://github.com/IT-and-MORE-Systems/simplego-messenger/tree/main/apps/multiplatform/desktop) | The same messenger on the laptop; runs inside SimpleGo OS |
| SimpleGo OS | [simplego-os](https://github.com/IT-and-MORE-Systems/simplego-os) | The hardened laptop system; off means encrypted |
| SimpleGo Phone | [simplego-phone](https://github.com/IT-and-MORE-Systems/simplego-phone) | Our own phone with an ESP32-P4 and a touchscreen |
| SimpleGo Hardware | [SimpleGo](https://github.com/IT-and-MORE-Systems/SimpleGo) | The ESP32 messenger: dedicated secure communication devices |
| SimpleGo MCU | [simplego-mcu](https://github.com/IT-and-MORE-Systems/simplego-mcu) | Control and automation on ESP32 microcontrollers |
| SimpleGo Provisioning | [simplego-provisioning](https://github.com/IT-and-MORE-Systems/simplego-provisioning) | The admin tool: checks, prepares, activates and delivers every device of a customer, sets its options, prepares its groups and directory |
| SimpleGo Distribution | [simplego-distribution](https://github.com/IT-and-MORE-Systems/simplego-distribution) | Install images and packages, built from source |

Website: [simplego.dev](https://simplego.dev)

---

## Status

Source code and hardware designs are published here as they are released.

Security vulnerabilities should be reported privately via GitHub's [vulnerability reporting](https://github.com/IT-and-MORE-Systems/simplego-phone/security) feature. See [SECURITY.md](SECURITY.md).

---

## License

| Component | License |
|:----------|:--------|
| Software | [AGPL-3.0](LICENSE) |

Legal notices: [docs/LEGAL.md](docs/LEGAL.md), [docs/TRADEMARK.md](docs/TRADEMARK.md), [docs/DISCLAIMER.md](docs/DISCLAIMER.md)

---

<p align="center">
  <i>SimpleGo is an independent open-source project by IT and More Systems, Recklinghausen, Germany.</i><br>
  <i>SimpleGo uses the open-source SimpleX Messaging Protocol (AGPL-3.0) for interoperable message delivery.</i><br>
  <i>It is not affiliated with or endorsed by any third party. See <a href="docs/DISCLAIMER.md">docs/DISCLAIMER.md</a> for full legal notices.</i>
</p>
