#pragma once
/**
 * @file netwifi_dns.h
 * @brief 强制门户用 DNS 应答构造（纯函数，方便 host 单测）
 *
 * 只做一件事：把客户端的一条 DNS 查询改写成"答案指向本机"的应答。
 * 放在头文件里是为了能用 host 的 gcc 直接跑单测——DNS 报文构造错误时，
 * 设备侧只会表现为"手机上不了网、不弹窗"，几乎无法从日志定位。
 *
 * 布局：头 12B | 问题段（原样回显） | 可选 1 条 A 记录 16B
 *
 * 设计要点见 netwifi_captive.c 顶部注释（ID/问题段回显、ARCOUNT 清零、AAAA 答 NODATA）。
 */

#include <stdint.h>
#include <string.h>

#ifdef __cplusplus
extern "C" {
#endif

#define NETWIFI_DNS_TTL_SEC 60

/**
 * 构造 DNS 应答。
 *
 * @param q      收到的查询报文
 * @param qlen   查询报文长度
 * @param out    输出缓冲
 * @param outsz  输出缓冲大小
 * @param ip     AP 的 IPv4（**host 字节序**，如 192.168.4.1 = 0xC0A80401）
 * @return 应答字节数；0 表示这条查询应当丢弃
 *
 * 丢弃条件：短于 12B、QR=1（本身是应答）、QDCOUNT != 1、问题段越界。
 * 非 A 类型（AAAA/HTTPS/ANY…）返回 NOERROR + 0 答案，让客户端回落到 A 记录。
 */
static inline int netwifi_dns_build_reply(const uint8_t *q, int qlen,
                                          uint8_t *out, int outsz, uint32_t ip)
{
    if (qlen < 12 || outsz < 64) return 0;
    if (q[2] & 0x80) return 0;                    /* QR=1：是应答，不处理 */
    if (((q[4] << 8) | q[5]) != 1) return 0;      /* 只处理单问题查询 */

    /* 跳过 QNAME：标签长度前缀 + 末尾 0；遇到压缩指针（0xC0）就视为结束 */
    int p = 12;
    while (p < qlen && q[p] != 0) {
        if ((q[p] & 0xC0) == 0xC0) { p += 2; break; }
        p += 1 + q[p];
        if (p > qlen) return 0;
    }
    if (p >= qlen) return 0;
    if (q[p] == 0) p++;                           /* QNAME 末尾的 0 */
    if (p + 4 > qlen) return 0;                   /* 还要有 QTYPE + QCLASS */

    const uint16_t qtype = (uint16_t)((q[p] << 8) | q[p + 1]);
    const int qend = p + 4;
    if (qend + 16 > outsz) return 0;

    memcpy(out, q, (size_t)qend);                 /* ID + 问题段原样带着 */
    out[2]  = 0x81;                               /* QR=1 Opcode=0 AA=0 TC=0 RD=1 */
    out[3]  = 0x80;                               /* RA=1 Z=0 RCODE=0(NOERROR) */
    out[4]  = 0; out[5]  = 1;                     /* QDCOUNT = 1 */
    out[8]  = 0; out[9]  = 0;                     /* NSCOUNT = 0 */
    out[10] = 0; out[11] = 0;                     /* ARCOUNT = 0：丢掉 EDNS0 OPT */

    int ancount = 0;
    if (qtype == 1) {                             /* A：答成 AP 自己 */
        uint8_t *a = out + qend;
        a[0] = 0xC0; a[1] = 0x0C;                 /* NAME：指向问题段的 QNAME */
        a[2] = 0; a[3] = 1;                       /* TYPE  = A  */
        a[4] = 0; a[5] = 1;                       /* CLASS = IN */
        a[6] = 0; a[7] = 0; a[8] = 0; a[9] = NETWIFI_DNS_TTL_SEC;
        a[10] = 0; a[11] = 4;                     /* RDLENGTH = 4 */
        a[12] = (uint8_t)(ip >> 24);
        a[13] = (uint8_t)(ip >> 16);
        a[14] = (uint8_t)(ip >> 8);
        a[15] = (uint8_t)ip;
        ancount = 1;
    }
    /* 其它类型保持 0 答案 = NODATA，客户端回落到 A，别硬答 IPv4 */
    out[6] = 0; out[7] = (uint8_t)ancount;
    return qend + ancount * 16;
}

#ifdef __cplusplus
}
#endif
