# Security Policy

## Supported Versions

| Version | Supported          |
| ------- | ------------------ |
| latest  | :white_check_mark: |

SimpleGo Phone is in active pre-release development. Security updates are applied
to the latest version on the main branch only.

## Reporting a Vulnerability

If you discover a security vulnerability in SimpleGo Phone, please report it
privately using GitHub's **Private Vulnerability Reporting** feature on
this repository. Do NOT open a public issue for security vulnerabilities.

**What to expect:**
- Acknowledgment within 72 hours
- Status update within 7 days
- Coordinated disclosure after a fix is available

**What to include:**
- Description of the vulnerability
- Steps to reproduce (if applicable)
- Affected component (firmware, messaging protocol, storage, touchscreen user interface, hardware design)
- Impact assessment

## Scope

SimpleGo Phone is our own phone for the SimpleGo suite, built on an ESP32-P4 with a touchscreen. Security-relevant areas include:
- The SimpleGo Phone firmware
- The implementation of the SimpleGo messenger protocol on the device
- Key storage and encrypted storage on the device
- The touchscreen user interface and the GO button
- The hardware designs, once they are published in this repository

## Contact

For non-vulnerability security questions, open a regular GitHub issue.
