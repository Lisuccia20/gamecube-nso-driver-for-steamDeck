#!/usr/bin/env python3
"""
Scanner BLE per GameCube Controller NSO
Usa Bleak per leggere i manufacturer data raw, poi lancia il driver C
"""

import asyncio
import sys
import subprocess
from bleak import BleakScanner

# Costanti dal tuo codice Python
JOYCON_MANUFACTURER_ID = 1363  # 0x0553
JOYCON_MANUFACTURER_PREFIX = bytes([0x01, 0x00, 0x03, 0x7E])

async def scan_for_gc_controller():
    """Scansiona per il GameCube Controller"""
    print("\n🔍 Scansione BLE per GameCube Controller...")
    print("💡 Tieni premuto SYNC sul controller (LED lampeggianti)\n")

    found = None

    def detection_callback(device, advertisement_data):
        nonlocal found

        # Controlla manufacturer data
        manufacturer_data = advertisement_data.manufacturer_data

        if JOYCON_MANUFACTURER_ID in manufacturer_data:
            data = manufacturer_data[JOYCON_MANUFACTURER_ID]

            print(f"[DEBUG] Device: {device.address}")
            print(f"[DEBUG]   Name: {device.name or 'Unknown'}")
            print(f"[DEBUG]   Company ID: 0x{JOYCON_MANUFACTURER_ID:04X} ({JOYCON_MANUFACTURER_ID})")
            print(f"[DEBUG]   Data bytes: {data.hex()}")
            print(f"[DEBUG]   Data: {list(data)}\n")

            # Verifica prefix
            if data.startswith(JOYCON_MANUFACTURER_PREFIX):
                print(f"✅ GameCube Controller trovato!")
                print(f"   MAC: {device.address}")
                print(f"   Nome: {device.name or 'Unknown'}")
                print(f"   Company ID: 0x{JOYCON_MANUFACTURER_ID:04X}")
                print(f"   Prefix: {list(JOYCON_MANUFACTURER_PREFIX)}\n")
                found = device.address

    # Scansiona per 15 secondi
    scanner = BleakScanner(detection_callback=detection_callback)

    print("⏳ Scansione in corso", end="", flush=True)
    await scanner.start()

    # Aspetta max 15 secondi o finché non trova
    for i in range(150):  # 15 secondi
        await asyncio.sleep(0.1)
        if i % 10 == 0:
            print(".", end="", flush=True)
        if found:
            break

    await scanner.stop()
    print("\n")

    return found

def launch_driver(mac_address, player_id=1):
    """Lancia il driver C con il MAC trovato"""
    print(f"🚀 Avvio driver per {mac_address} (Player {player_id})...\n")

    try:
        # Lancia il driver C (senza sudo perché lo script è già sudo)
        result = subprocess.run(
            ["./gc_nso_driver", str(mac_address), str(player_id)],
            check=False
        )
        return result.returncode
    except FileNotFoundError:
        print("❌ Driver 'gc_nso_driver' non trovato!")
        print("   Assicurati che sia compilato nella stessa directory")
        return 1
    except Exception as e:
        print(f"❌ Errore nell'avvio del driver: {e}")
        return 1

async def main():
    print("═" * 47)
    print("  Scanner BLE GameCube Controller Nintendo")
    print("  Company ID: 0x0553 (1363)")
    print("  Prefix: [0x01, 0x00, 0x03, 0x7E]")
    print("═" * 47)

    try:
        mac_address = await scan_for_gc_controller()

        if mac_address:
            return launch_driver(mac_address, player_id=1)
        else:
            print("❌ GameCube Controller non trovato\n")
            print("Risoluzione problemi:")
            print("1. Tieni premuto SYNC per 3+ secondi (LED lampeggiano)")
            print("2. Assicurati che Bluetooth sia attivo")
            print("3. Spegni altri dispositivi Nintendo nelle vicinanze")
            print("4. Riprova: sudo python3 gc_scanner.py\n")
            return 1

    except KeyboardInterrupt:
        print("\n\n⚠️  Scansione interrotta dall'utente")
        return 130
    except Exception as e:
        print(f"\n❌ Errore: {e}")
        return 1

if __name__ == "__main__":
    # Verifica dipendenze
    try:
        import bleak
    except ImportError:
        print("❌ Bleak non installato!")
        print("   Installa con: pip install bleak")
        sys.exit(1)

    # Esegui
    exit_code = asyncio.run(main())
    sys.exit(exit_code)
