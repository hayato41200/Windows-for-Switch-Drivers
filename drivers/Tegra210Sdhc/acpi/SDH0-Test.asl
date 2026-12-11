DefinitionBlock ("", "SSDT", 2, "NVIDIA", "T210SDH0", 0x00000001)
{
    Scope (_SB)
    {
        // Standalone compiler test for the SDH0 resource declaration.
        Device (SDH0)
        {
            Name (_HID, "NVDA0101")
            Name (_CID, "PNP0D40")
            Name (_UID, Zero)
            Name (_CCA, Zero)
            Name (_RMV, Zero)

            Name (_CRS, ResourceTemplate ()
            {
                Memory32Fixed (ReadWrite, 0x700B0000, 0x0200)
                Interrupt (ResourceConsumer, Level, ActiveHigh, Exclusive)
                {
                    0x0000002E
                }
            })

            Method (_STA, 0, NotSerialized)
            {
                Return (0x0F)
            }

            // The slot is the boot disk and cannot be removed while Windows runs.
            // sdport reads _RMV of the slot child (_ADR = slot 0); with Zero the SD disk
            // is reported as fixed, so Windows can keep a paging file on C:.
            Device (SDMM)
            {
                Name (_ADR, Zero)
                Name (_RMV, Zero)
            }
        }
    }
}
