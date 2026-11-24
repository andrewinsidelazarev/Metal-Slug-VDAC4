; Прямой вход в папку, указанную пользователем. FAT32_FIND поддерживает
; длинные имена: короткий псевдоним R-TYPE~1 не угадываем. Ищутся только
; три компонента пути, каталоги остальных игр вообще не открываются.
LocateInstalledGame:
        call ScanGeometry
        jr nz,.io_error
        call FAT32_SET_ROOT
        jr c,.io_error
        ld hl,InstallGames
        call .enter
        ret c
        ld hl,InstallPlatform
        call .enter
        ret c
        ld hl,InstallTitle
        call .enter
        ret c
        ld hl,ElfSpec
        call FAT32_FIND
        jr c,.io_error
        jr z,.missing_elf
        ld hl,WadFull
        call FAT32_FIND
        jr c,.io_error
        jr z,.missing_dat
        ; TLSTCAT принимает адрес результата в DE, не в HL.
        ld de,GameDir
        call FAT32_GET_DIR_CLUSTER
        or a
        ret
.enter:
        call FAT32_FIND
        jr c,.io_error
        jr z,.missing_dir
        call FAT32_SET_DIR
        jr nz,.io_error
        or a
        ret
.missing_dir:
        ld hl,InstallMissing
        jr .not_found
.missing_elf:
        ld hl,MsgMissingElf
        jr .not_found
.missing_dat:
        ld hl,MsgMissingWad
.not_found:
        ld (BootMessage),hl
        ld a,#F1
        scf
        ret
.io_error:
        ld hl,MsgReadError
        ld (BootMessage),hl
        or a
        jr nz,.failed
        ld a,#E1
.failed:
        scf
        ret
InstallGames: db #10,"GAMES",0
InstallPlatform: db #10,"VDAC4",0
InstallTitle: db #10,"Metal Slug",0
InstallMissing: db "FOLDER NOT FOUND: GAMES/VDAC4/METAL SLUG",0
