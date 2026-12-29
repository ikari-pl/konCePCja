/* crtc_types.h — CRTC type metadata.
 *
 * Static facts about the four CRTC variants (which chip ships in which CPC
 * model, chip names, manufacturers). Pure lookup tables for the Machine menu,
 * the IPC server and machine configuration; the chip itself is hw/crtc.h. */

#pragma once

unsigned char crtc_type_for_model(unsigned int cpc_model);
// The chip to fit: the one chosen (0..3), else the model's own.
unsigned char crtc_type_to_fit(int chosen, unsigned int cpc_model);
const char* crtc_type_chip_name(unsigned char crtc_type);
const char* crtc_type_manufacturer(unsigned char crtc_type);
