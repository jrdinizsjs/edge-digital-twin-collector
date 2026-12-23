#!/usr/bin/env python3
# =============================================================================
# growatt_simulator.py  -  Simula um inversor Growatt respondendo Modbus RTU
# =============================================================================
# PARA QUE SERVE
#   Faz o computador se comportar como se fosse o inversor: fica esperando
#   pedidos Modbus na porta serial (via o seu conversor USB-RS485) e responde
#   com valores de exemplo, no MESMO formato que o inversor real usaria.
#   Assim voce pode testar o comando "inversor read" da placa sem precisar
#   estar no local onde o inversor de verdade esta instalado.
#
# COMO CONECTAR (bancada, em casa)
#   Conversor USB-RS485  <-- A/B -->  RS-485 da placa ESP32
#   Ligue A do conversor no A da placa, e B no B da placa (nao junte A com B).
#   NAO conecte o inversor real ao mesmo tempo que este simulador.
#
# COMO USAR
#   1) Instale a biblioteca de porta serial (uma vez so):
#        pip install pyserial
#   2) Descubra a porta do SEU conversor USB-RS485 (Gerenciador de
#      Dispositivos do Windows, ou "python -m serial.tools.list_ports").
#      Repare que e uma porta DIFERENTE da porta da placa ESP32 (a porta da placa, no seu
#      caso) -- sao dois cabos USB diferentes.
#   3) Rode:
#        python growatt_simulator.py COM7
#      (troque COM7 pela porta do conversor)
#   4) No monitor serial da placa, digite:  inversor read
# =============================================================================
import sys
import time
import struct

try:
    import serial
except ImportError:
    print("Erro: falta a biblioteca pyserial. Instale com: pip install pyserial")
    sys.exit(1)

# Endereco Modbus que o simulador vai responder (precisa bater com o que a
# placa usa; por padrao a placa pergunta pelo endereco 1).
SLAVE_ID = 1

# Codigo da funcao usada para os dados de medicao (igual ao firmware).
FUNCTION_READ_INPUT_REGISTERS = 0x04

# -----------------------------------------------------------------------------
# CRC-16 do Modbus. Este e o MESMO algoritmo usado no firmware (modbus.cpp),
# reescrito aqui em Python. Se um dos dois estivesse diferente, a comunicacao
# nunca funcionaria -- por isso os dois precisam usar exatamente esta conta.
# -----------------------------------------------------------------------------
def crc16_modbus(data: bytes) -> int:
    crc = 0xFFFF
    for byte in data:
        crc ^= byte
        for _ in range(8):
            if crc & 0x0001:
                crc = (crc >> 1) ^ 0xA001
            else:
                crc >>= 1
    return crc


# -----------------------------------------------------------------------------
# "Banco de registradores" simulado: representa a memoria interna do
# inversor. Os enderecos e valores seguem o protocolo Growatt (mesmos usados
# no firmware, arquivo inverter.cpp). Cada posicao do dicionario e um
# registrador de 16 bits.
# -----------------------------------------------------------------------------
def build_fake_registers():
    regs = [0] * 110  # registradores 3000 (indice 0) a 3109 (indice 109)

    def set32(offset_high, value_x10):
        # Grava um valor de 32 bits em dois registradores (H depois L),
        # igual ao inversor real faz para potencia e energia.
        regs[offset_high] = (value_x10 >> 16) & 0xFFFF
        regs[offset_high + 1] = value_x10 & 0xFFFF

    regs[0] = 1                      # 3000: status = 1 (gerando energia)
    set32(1, 25000)                  # 3001-3002: Ppv = 2500.0 W (escala 0.1)
    regs[3] = 3650                   # 3003: Vpv1 = 365.0 V
    regs[4] = 68                     # 3004: Ipv1 = 6.8 A
    set32(5, 12500)                  # 3005-3006: Ppv1 = 1250.0 W
    regs[7] = 3600                   # 3007: Vpv2 = 360.0 V
    regs[8] = 65                     # 3008: Ipv2 = 6.5 A
    set32(9, 12500)                  # 3009-3010: Ppv2 = 1250.0 W
    set32(19, 24800)                 # 3019-3020: Psys = 2480.0 W
    set32(21, 500)                   # 3021-3022: Qac = 50.0 VAr
    set32(23, 24800)                 # 3023-3024: Pac = 2480.0 W
    regs[25] = 6001                  # 3025: Fac = 60.01 Hz
    regs[26] = 2200                  # 3026: Vac1 = 220.0 V
    regs[27] = 113                   # 3027: Iac1 = 11.3 A
    set32(28, 24900)                 # 3028-3029: Pac1 = 2490.0 VA
    set32(41, 500)                   # 3041-3042: Ptouser_total = 50.0 W
    set32(43, 2000)                  # 3043-3044: Ptogrid_total = 200.0 W
    set32(45, 24800)                 # 3045-3046: Ptoload_total = 2480.0 W
    set32(47, 720000)                # 3047-3048: Time_total = 100.0 h (0.5s * 720000 = 360000s = 100h)
    set32(49, 182)                   # 3049-3050: energia hoje = 18.2 kWh
    set32(51, 456789)                # 3051-3052: energia total = 45678.9 kWh
    set32(53, 456789)                # 3053-3054: Epv_total = 45678.9 kWh
    set32(55, 91)                    # 3055-3056: Epv1_today = 9.1 kWh
    set32(57, 228394)                # 3057-3058: Epv1_total = 22839.4 kWh
    set32(59, 91)                    # 3059-3060: Epv2_today = 9.1 kWh
    set32(61, 228395)                # 3061-3062: Epv2_total = 22839.5 kWh
    set32(67, 20)                    # 3067-3068: Etouser_today = 2.0 kWh
    set32(69, 5000)                  # 3069-3070: Etouser_total = 500.0 kWh
    set32(71, 50)                    # 3071-3072: Etogrid_today = 5.0 kWh
    set32(73, 12000)                 # 3073-3074: Etogrid_total = 1200.0 kWh
    set32(75, 182)                   # 3075-3076: Eload_today = 18.2 kWh
    set32(77, 44000)                 # 3077-3078: Eload_total = 4400.0 kWh
    regs[87] = 850                   # 3087: ISO = 850 kOhm
    regs[88] = 5                     # 3088: DCI_R = 0.5 mA
    regs[91] = 2                     # 3091: GFCI = 2 mA
    regs[93] = 452                   # 3093: temperatura = 45.2 C
    regs[94] = 480                   # 3094: Temp2 (IPM) = 48.0 C
    regs[95] = 410                   # 3095: Temp3 (boost) = 41.0 C
    regs[100] = 998                  # 3100: IPF = 99.8 (fator de potencia * 1000? protocolo usa 0-20000, ver nota)
    regs[101] = 90                   # 3101: RealOPPercent = 90%
    regs[105] = 0                    # 3105: Fault Maincode = 0 (sem falha)
    regs[106] = 0                    # 3106: Warn Maincode = 0 (sem aviso)
    return regs


def handle_request(request: bytes, registers):
    """Monta a resposta Modbus para um pedido de leitura, ou None se invalido."""
    if len(request) < 8:
        return None

    slave_id, function, addr_hi, addr_lo, qty_hi, qty_lo, crc_lo, crc_hi = struct.unpack(
        ">BBBBBBBB", request[:8]
    )
    received_crc = crc_lo | (crc_hi << 8)
    calc_crc = crc16_modbus(request[:6])
    if received_crc != calc_crc:
        print(f"  [simulador] CRC do pedido nao confere (ignorando)")
        return None

    if slave_id != SLAVE_ID or function != FUNCTION_READ_INPUT_REGISTERS:
        print(f"  [simulador] pedido para outro endereco/funcao (ignorando)")
        return None

    start = (addr_hi << 8) | addr_lo
    qty = (qty_hi << 8) | qty_lo
    base = 3000
    if start < base or start + qty > base + len(registers):
        print(f"  [simulador] endereco fora do intervalo simulado (ignorando)")
        return None

    print(f"  [simulador] pedido OK: registradores {start}..{start + qty - 1}")

    body = bytes([slave_id, function, qty * 2])
    for i in range(qty):
        value = registers[start - base + i]
        body += struct.pack(">H", value)

    crc = crc16_modbus(body)
    return body + struct.pack("<H", crc)  # CRC vai low-byte primeiro


def main():
    if len(sys.argv) < 2:
        print("Uso: python growatt_simulator.py <PORTA>   (ex.: COM7)")
        sys.exit(1)

    port_name = sys.argv[1]
    registers = build_fake_registers()

    print(f"Abrindo {port_name} a 9600 bps (8N1)...")
    ser = serial.Serial(port_name, baudrate=9600, bytesize=8, parity="N",
                         stopbits=1, timeout=0.5)
    print("Simulador rodando. Aguardando pedidos da placa (Ctrl+C para sair)...")

    buffer = bytearray()
    try:
        while True:
            chunk = ser.read(64)
            if chunk:
                buffer += chunk
                # Um pedido de leitura sempre tem exatamente 8 bytes.
                while len(buffer) >= 8:
                    frame = bytes(buffer[:8])
                    del buffer[:8]
                    print(f"[{time.strftime('%H:%M:%S')}] pedido recebido: {frame.hex(' ')}")
                    response = handle_request(frame, registers)
                    if response:
                        ser.write(response)
                        print(f"  -> resposta enviada ({len(response)} bytes)")
    except KeyboardInterrupt:
        print("\nEncerrado.")
    finally:
        ser.close()


if __name__ == "__main__":
    main()
