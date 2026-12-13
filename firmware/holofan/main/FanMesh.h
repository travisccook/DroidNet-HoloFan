// The HoloFan as a WCB mesh node: radio bring-up from the
// stored NodeConfig, #HLF / #HLZ dispatch, broadcast query replies, RTERM and
// the UART0 "mesh ..." / "hl ..." console commands. Everything runs on the
// mesh task except the ESP-NOW receive callback (MeshRadioIdf) and
// fanMeshConsoleLine (console task), which only copy.
#ifndef FAN_MESH_H
#define FAN_MESH_H
#include <stdint.h>
#include "ClipList.h"
#include "ListMailbox.h"
#include "ListRecord.h"

// Load the config and start the mesh task (the mesh stays off without a
// mesh password; the console keeps working).
void fanMeshStart();
// A line typed on UART0 (any task; copied into a queue).
void fanMeshConsoleLine(const char* line);
// A con() line now reaches a WCB as RTERM (an RTERM target exists and the
// node is on the mesh, or a #HLFY hold keeps lines for after it). Any task;
// a racy read is fine (0.9.8: the MCU task latches reports when false).
bool fanMeshCanSend();
// The mesh TX power in dBm that #HLFO saved (8 when never set). Any task.
int fanMeshTxDbm();

// 0.9.22 clip lists (ListMailbox.h). The mailbox: FanMcu attaches it before
// it starts the MCU task, whose runner plays the list; the mesh task puts
// starts in, ends lists by the end rule and sends the [list] lines.
fanlogic::ListMailbox& fanMeshLists();
// The list record, in .noinit RAM: it survives an ESP reset.
fanlogic::ListRecord& fanMeshListRecord();
// Another task ends the list (a clip lease: UPLOAD, untakenToo false); the
// mesh task's next pass sends the ended line.
void fanMeshListEnd(holofan::ListWhy why, bool untakenToo);
// A start now would be refused as busy: a #HLFY/#HLFE/#HLFJ test runs, or
// the fan is not on the mesh (maintenance). Any task; a racy read is fine.
bool fanMeshListBusy();
// The mesh task's stack high-water mark in bytes, refreshed once a second
// (#HLFQ's hwm=). Any task.
uint32_t fanMeshStackFree();

#endif
