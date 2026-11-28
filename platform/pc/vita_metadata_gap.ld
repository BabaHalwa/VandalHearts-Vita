/* vita-elf-create appends SCE metadata to the executable segment.
 * Reserve one page before the writable segment while retaining the SDK layout. */
SECTIONS
{
    . = ALIGN(0x1000) + 0x1000;
}
INSERT BEFORE .init_array;
