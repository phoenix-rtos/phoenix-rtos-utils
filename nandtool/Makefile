#
# Makefile for Phoenix-RTOS nandtool
#
# Copyright 2021 Phoenix Systems
#

NAME := nandtool
LOCAL_PATH = $(call my-dir)
LOCAL_SRCS := flashmng.c nandtool.c
LOCAL_INSTALL_PATH := /bin
LIBS := libsha256

ifneq (, $(findstring imx6ull, $(TARGET)))
  LOCAL_CFLAGS += -DHAS_BCB
  LOCAL_SRCS += bcb.c bch.c
  LOCAL_SBOM := sbom.json
endif

include $(binary.mk)
