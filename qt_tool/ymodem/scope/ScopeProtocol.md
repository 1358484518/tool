# 示波器协议

采集卡上的 ADC 只产生原始计数。采集卡按本协议把计数发出去。上位机示波器的工作线程负责拼帧、校验、把计数换成电压，再按界面当前窗口做最小/最大抽点。界面只画工作线程交来的点。

字节序为小端。CRC16 为 Modbus，低字节在前，计算范围都不含帧头 `55 AA`。

## 设置帧

采样开始前发一次。通道数、位数或幅度变化时再发，示波器会清空已有波形再按新设置接收。

| 字段 | 长度 | 含义 |
|---|---|---|
| 帧头 | 2 | `55 AA` |
| 类型 | 1 | `01` |
| 通道数 | 1 | 1 到 16 |
| ADC 位数 | 1 | 8 到 32 |
| 编码 | 1 | `0` 有符号补码，双极性；`1` 无符号，单极性 |
| 点间隔 | u32 | 纳秒。各路相同。点的时间 = 序号 × 点间隔 |
| 电压幅度 | float32 × 通道数 | 每路一个，单位伏，通道 0 在前 |
| CRC16 | 2 | 从类型算到幅度末尾 |

换算：

- 双极性：`电压 = 原始计数 / 2^(位数-1) × 电压幅度`。16 位时 `±32768` 对应 `±幅度`。
- 单极性：`电压 = 原始计数 / (2^位数 - 1) × 电压幅度`。16 位时 `0～65535` 对应 `0～幅度`。

有符号数按接线宽做符号扩展。位数不超过 16 时接线宽 2 字节，否则 4 字节。

## 数据帧

一帧里每路点数相同，按点交错：点 0 通道 0、点 0 通道 1、……、点 1 通道 0。

| 字段 | 长度 | 含义 |
|---|---|---|
| 帧头 | 2 | `55 AA` |
| 类型 | 1 | `02` |
| 通道数 | 1 | 与最近一次设置帧相同 |
| 序号 | u16 | 每帧加 1，用于发现丢帧 |
| 点数 | u16 | 本帧每一路的点数，1 到 4096 |
| 数据 | 点数 × 通道数 × 接线宽 | 原始计数，不是电压 |
| CRC16 | 2 | 从类型算到数据末尾 |

序号不连续时，中间按「丢掉的帧数 × 本帧点数」留出时间空档，不把后面的点往前挪。没收到设置帧之前的数据帧丢掉。

串口是字节流，一帧可以拆在多次接收里。UDP 一包可以含多帧。两种链路都先找 `55 AA`，校验失败就丢掉一个字节再找。

## C 发送示例

下面两个函数按本协议组帧。CRC 与上位机 `ProtocolUtils::crc16Modbus` 相同：初值 `0xFFFF`，多项式 `0xA001`。`UartWrite` 换成实际的串口或 UDP 发送即可。

```c
#include <stdint.h>
#include <string.h>

/* 本示例：1 路、16 位、有符号、点间隔 1000 ns（1 MHz）、满量程 ±3.3 V。
 * 电压幅度按通道数重复。1 路设置帧共 16 字节，N 路是 12 + 4*N 字节。 */
#define SCOPE_CHANNELS    1u
#define SCOPE_BITS        16u
#define SCOPE_INTERVAL_NS 1000u
#define SCOPE_AMPLITUDE   3.3f
#define SCOPE_SAMPLES     128u   /* 每帧每路点数，1～4096 */

/* Modbus CRC16。len 是参与计算的字节数，结果低字节先发送。 */
static uint16_t Crc16Modbus(const uint8_t *data, uint16_t len)
{
    uint16_t crc = 0xFFFFu;
    uint16_t i;
    uint8_t bit;

    for (i = 0; i < len; i++)
    {
        crc ^= data[i];
        for (bit = 0; bit < 8u; bit++)
        {
            if ((crc & 0x0001u) != 0u)
            {
                crc = (uint16_t)((crc >> 1) ^ 0xA001u);
            }
            else
            {
                crc >>= 1;
            }
        }
    }
    return crc;
}

/* 把一个小端 u16 写入 buf，返回写入后的位置。 */
static uint8_t *PutU16(uint8_t *p, uint16_t value)
{
    p[0] = (uint8_t)value;
    p[1] = (uint8_t)(value >> 8);
    return p + 2;
}

/* 把一个小端 u32 写入 buf。点间隔用这个函数。 */
static uint8_t *PutU32(uint8_t *p, uint32_t value)
{
    p[0] = (uint8_t)value;
    p[1] = (uint8_t)(value >> 8);
    p[2] = (uint8_t)(value >> 16);
    p[3] = (uint8_t)(value >> 24);
    return p + 4;
}

/* 把 IEEE754 float32 按小端写入。用移位，避免大端单片机直接拷贝内存。 */
static uint8_t *PutF32(uint8_t *p, float value)
{
    union
    {
        float f;
        uint32_t u;
    } bits;

    bits.f = value;
    return PutU32(p, bits.u);
}

/*
 * 上电或改量程时发一次设置帧。
 * coding：0 有符号补码（±幅度），1 无符号（0～幅度）。
 * amplitude[i] 是第 i 路的电压幅度，单位伏，通道 0 在前。
 * 编码填 0 时，高于 32767 的无符号计数会被上位机读成负数。
 * 0～3.3 V 的 ADC 应把 coding 设为 1。
 */
static void ScopeSendSetup(uint8_t coding, const float *amplitude)
{
    /* 头 10 字节 + 每路 4 字节幅度 + 2 字节 CRC */
    uint8_t frame[10 + 4u * SCOPE_CHANNELS + 2u];
    uint8_t *p = frame;
    uint16_t crc;
    uint8_t ch;

    *p++ = 0x55;                 /* 帧头 */
    *p++ = 0xAA;
    *p++ = 0x01;                 /* 类型：设置 */
    *p++ = SCOPE_CHANNELS;       /* 1～16 */
    *p++ = SCOPE_BITS;           /* 8～32，决定满量程分母和接线宽 */
    *p++ = coding;               /* 0 双极性，1 单极性 */
    p = PutU32(p, SCOPE_INTERVAL_NS); /* 点间隔，纳秒 */
    for (ch = 0; ch < SCOPE_CHANNELS; ch++)
    {
        p = PutF32(p, amplitude[ch]); /* 该路满量程电压 */
    }
    /* CRC 从类型字节算到最后一路幅度，不含 55 AA，也不含 CRC 自己 */
    crc = Crc16Modbus(&frame[2], (uint16_t)(p - &frame[2]));
    p = PutU16(p, crc);
    UartWrite(frame, (uint16_t)(p - frame));
}

/*
 * 发一帧原始计数。samples 是每路点数。
 * raw 按点交错：raw[点 * 通道数 + 通道]。
 * 位数 ≤16 时每个计数 2 字节，否则 4 字节。这里按 16 位无符号写出。
 * 序号每帧加 1，从 0 开始即可。
 */
static uint16_t s_seq;

static void ScopeSendData(const uint16_t *raw, uint16_t samples)
{
    /* 头 8 字节 + 数据 + 2 字节 CRC。16 位、128 点、1 路时数据区 256 字节。 */
    uint8_t frame[8 + 2u * SCOPE_CHANNELS * SCOPE_SAMPLES + 2u];
    uint8_t *p = frame;
    uint16_t crc;
    uint16_t i;
    uint8_t ch;

    if ((samples == 0u) || (samples > 4096u))
    {
        return;
    }
    *p++ = 0x55;
    *p++ = 0xAA;
    *p++ = 0x02;                 /* 类型：数据 */
    *p++ = SCOPE_CHANNELS;       /* 必须和设置帧相同 */
    p = PutU16(p, s_seq);        /* 帧序号 */
    p = PutU16(p, samples);      /* 每路点数 */
    for (i = 0; i < samples; i++)
    {
        for (ch = 0; ch < SCOPE_CHANNELS; ch++)
        {
            /* 无符号原样发送。63685 这样的计数高位是 1，编码必须是 1，否则上位机显示成负数。 */
            p = PutU16(p, raw[i * SCOPE_CHANNELS + ch]);
        }
    }
    crc = Crc16Modbus(&frame[2], (uint16_t)(p - &frame[2]));
    p = PutU16(p, crc);
    UartWrite(frame, (uint16_t)(p - frame));
    s_seq++;
}
```

1 路、编码 0、幅度 3.3 V 时，设置帧就是 16 字节，和固定数组 `frame[16]` 的写法一致。多路时按上面的长度算，不要仍发 16 字节。
