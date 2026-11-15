;/*
;* Copyright (c) 2009 Nokia Corporation and/or its subsidiary(-ies).
;* All rights reserved.
;* This component and the accompanying materials are made available
;* under the terms of the License "Eclipse Public License v1.0"
;* which accompanies this distribution, and is available
;* at the URL "http://www.eclipse.org/legal/epl-v10.html".
;*
;* Initial Contributors:
;* Nokia Corporation - initial contribution.
;*
;* Contributors:
;* symbian-s5360: totoro (Samsung GT-S5360, Broadcom BCM21553) board, derived
;* from the Syborg bootstrap. Register facts: docs/hardware/bcm21553-totoro.md
;* and docs/boot/device-facts.md in the symbian-s5360 repository.
;*
;* Description: totoro bootstrap hardware definitions
;*
;*/

;-------------------------------------------------------------------------------
; Physical memory (see docs/native/eka2-port.md)
;   0x80000000-0x815FFFFF  modem (CP) side: never RAM for us
;   0x81600000-0x817FFFFF  boot stub + its vectors
;   0x81800000-0x857FFFFF  this ROM image (64 MB slot), placed by kexec_stub "chain"
;   0x85800000-0x97FFFFFF  EKA2 RAM, 296 MB (Linux had mem=362M from 0x81600000)
;-------------------------------------------------------------------------------
KHwRamBaseAddr		EQU	0x85800000
KHwRamSizeMb		EQU	296
KHwRamSize		EQU	0x12800000

KHwRomImageBase		EQU	0x81800000	; BCM_CHAIN_ROM_ADDR
KHwRomImageMax		EQU	0x04000000	; 64 MB (the 5800 hybrid core is 45 MB)

;-------------------------------------------------------------------------------
; I/O, physical. Each is one 4K page except scratch RAM (16 pages).
;-------------------------------------------------------------------------------
KHwBaseIntc		EQU	0x08810000
KHwBaseGptPage		EQU	0x08830000	; GPT block at +0x100
KHwBaseUartA		EQU	0x08820000
KHwBaseLcdc		EQU	0x08030000
KHwBaseClkPwr		EQU	0x08140000
KHwBaseSysCfg		EQU	0x08880000
KHwBaseWdt		EQU	0x088A0000	; WDT2 (Linux's) at +0x10
KHwBaseSoftRst		EQU	0x088E0000
KHwBaseSdio3		EQU	0x08400000
KHwBaseGpio		EQU	0x088CE000
KHwBaseScratch		EQU	0x28000000	; 64K on-chip scratch RAM

;-------------------------------------------------------------------------------
; Linear addresses: HW banks are mapped in GetHwBanks order from
; KPrimaryIOBase, one slot per 4K page. Must match specific/syborg.h.
;-------------------------------------------------------------------------------
KHwLinSeparation	EQU	0x1000
KHwLinBaseRegisters	EQU	KPrimaryIOBase
KHwLinBaseIntc		EQU	KHwLinBaseRegisters + 0x00*KHwLinSeparation
KHwLinBaseGptPage	EQU	KHwLinBaseRegisters + 0x01*KHwLinSeparation
KHwLinBaseUartA		EQU	KHwLinBaseRegisters + 0x02*KHwLinSeparation
KHwLinBaseLcdc		EQU	KHwLinBaseRegisters + 0x03*KHwLinSeparation
KHwLinBaseClkPwr	EQU	KHwLinBaseRegisters + 0x04*KHwLinSeparation
KHwLinBaseSysCfg	EQU	KHwLinBaseRegisters + 0x05*KHwLinSeparation
KHwLinBaseWdt		EQU	KHwLinBaseRegisters + 0x06*KHwLinSeparation
KHwLinBaseSoftRst	EQU	KHwLinBaseRegisters + 0x07*KHwLinSeparation
KHwLinBaseSdio3		EQU	KHwLinBaseRegisters + 0x08*KHwLinSeparation
KHwLinBaseGpio		EQU	KHwLinBaseRegisters + 0x09*KHwLinSeparation
KHwLinBaseScratch	EQU	KHwLinBaseRegisters + 0x0A*KHwLinSeparation

;-------------------------------------------------------------------------------
; Register offsets used by the bootstrap
;-------------------------------------------------------------------------------
KHoUartThr		EQU	0x00		; 8250, 4-byte stride, byte access
KHoUartLsr		EQU	0x14
KUartLsrThre		EQU	0x20
KUartSpinMax		EQU	1		; one try: no cable yet, the log ring has everything

KHoGptCsr0		EQU	0x104		; GPT block at +0x100 in its page
KHoGptReload0		EQU	0x108
KGptCsrEn		EQU	0x80000000
KGptCsrPwrOn		EQU	0x01000000

KSoftRstSoftRst		EQU	0x08
KHoInform3		EQU	0x4010		; scratch RAM: reboot mode for the bootloader
KRebootRecovery		EQU	0x12345674	; REBOOT_PREFIX | REBOOT_MODE_RECOVERY

; Log ring (BCM_LOG_* in assp-bcm21553/include/bcm21553.h)
KHoLogHdr		EQU	0x5100		; { magic, chars written }
KHoLogData		EQU	0x1000
KLogSize		EQU	0x2000
KLogMagic		EQU	0x31474F4C	; "LOG1"

	END
