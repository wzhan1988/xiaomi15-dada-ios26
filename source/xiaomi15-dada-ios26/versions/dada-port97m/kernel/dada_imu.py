"""Port 9-Axis IMU / SPU / ADSP SSC + FastRPC sensorspd to Xiaomi 15 (dada) XNU."""
from hashlib import sha256
import json
from pathlib import Path
import shutil
import subprocess

HERE = Path(__file__).resolve().parent

IOREG_H_PATH = Path('iokit/IOKit/IORegistryEntry.h')
IOREG_H_SHA = '3eedbdac6256e6983eaf4d294ba586d4cef016fa3b4345e039063c8760996ccc'
IOREG_CPP_PATH = Path('iokit/Kernel/IORegistryEntry.cpp')
IOREG_CPP_SHA = '50e1ea9a8aca9618fe71b7eaa8d95b63b96561d59d332147bfd5280a51d18bc8'
BSD_INIT_PATH = Path('bsd/kern/bsd_init.c')
BSD_INIT_SHA = '07b3632f35c93c4c542fdd080688ec7a65ae552fb762b6719b33a691a4258c0a'
LOADER_RETURN_PATH = Path('osfmk/arm64/loader_return.c')
LOADER_RETURN_SHA = '663b7f13ee0863170a3327c0f1a2fe9fff58d476eb0e356ae2bd2034c5eb99ab'
ADSP_PATH = Path('bsd/dev/redwood_adsp.c')
ADSP_SHA = '80b91f4e0da07a3780fa15e55d42dd5241601a546bd8e79049db6695c19037bd'
MODEM_PATH = Path('bsd/dev/hakios_nx789j_modem.c')
MODEM_SHA = '69ade84f126b293ccd79554e8db156042557800bc5fd6b33fa8338df90fc3b9f'

IMU_MARKERS = (
    b'DadaSPU: AppleSPUHIDDevice, AppleSPUTimesync, AppleSPU registered',
    b'dada-sensors: /dev/annibale-sensors ready (ADSP SSC only, K90 GPIO bitbang disabled',
    b'dada-fastrpc: FastRPC sensorspd listener started',
    b'dada-fastrpc: apps_smmu compute-cb@2 bank=',
)


def _replace_once(source, before, after):
    if source.count(before) != 1:
        raise ValueError(f'Expected one source anchor: {before!r}')
    return source.replace(before, after, 1)


def ioreg_header_source(source):
    """Add IORegistryEntry::setRegistryEntryID(uint64_t) (K90 patch 93)."""
    return _replace_once(
        source,
        '\tuint64_t getRegistryEntryID( void );\n',
        '\tuint64_t getRegistryEntryID( void );\n\n'
        '\tvoid setRegistryEntryID( uint64_t id );\n',
    )


def ioreg_cpp_source(source):
    """Implement IORegistryEntry::setRegistryEntryID(uint64_t) (K90 patch 94)."""
    return _replace_once(
        source,
        '\tif (reserved) {\n'
        '\t\treturn reserved->fRegistryEntryID;\n'
        '\t} else {\n'
        '\t\treturn 0;\n'
        '\t}\n'
        '}\n',
        '\tif (reserved) {\n'
        '\t\treturn reserved->fRegistryEntryID;\n'
        '\t} else {\n'
        '\t\treturn 0;\n'
        '\t}\n'
        '}\n\n'
        'void\nIORegistryEntry::setRegistryEntryID( uint64_t id )\n{\n'
        '\tif (reserved && id != 0) {\n'
        '\t\treserved->fRegistryEntryID = id;\n'
        '\t}\n}\n',
    )


def adsp_source(source):
    """Wire redwood_sensors_service_event() on QMI SNS_CLIENT (400), expand FastRPC intents,
    request >=512B remote intent for CHANNEL_FASTRPC (matching K90), and log FastRPC GLINK events."""
    source = _replace_once(
        source,
        'enum { CHANNEL_QRTR, CHANNEL_APR, CHANNEL_PMIC, CHANNEL_FASTRPC, CHANNELS };',
        'extern void redwood_tl(const char *format, ...) __printflike(1, 2);\n'
        'enum { CHANNEL_QRTR, CHANNEL_APR, CHANNEL_PMIC, CHANNEL_FASTRPC, CHANNELS };',
    )
    source = _replace_once(
        source,
        '[CHANNEL_FASTRPC] = { .name = "fastrpcglink-apps-dsp", .ours = 4, .intents = { { 0x100, 16 }, { 0, 0 }, { 0, 0 } } },',
        '[CHANNEL_FASTRPC] = { .name = "fastrpcglink-apps-dsp", .ours = 4, .intents = { { 0x400, 8 }, { 0, 0 }, { 0, 0 } } },',
    )
    source = _replace_once(
        source,
        '\t\t\tif (channel->theirs != 0 && channel->acknowledged && !channel->open) {\n'
        '\t\t\t\tchannel->open = true;',
        '\t\t\tif (channel->theirs != 0 && channel->acknowledged && !channel->open) {\n'
        '\t\t\t\tchannel->open = true;\n'
        '\t\t\t\tif (c == CHANNEL_FASTRPC) {\n'
        '\t\t\t\t\tredwood_tl("adsp-glink: CHANNEL_FASTRPC open (ours=%u theirs=%u)\\n", channel->ours, channel->theirs);\n'
        '\t\t\t\t}',
    )
    source = _replace_once(
        source,
        '\t\tif (!fits && !asked) {\n'
        '\t\t\tchannel->request_answered = false;\n'
        '\t\t\tglink_say(g, GLINK_INTENT_REQUEST, channel->ours, length, NULL, 0);\n'
        '\t\t\tasked = true;\n'
        '\t\t}',
        '\t\tif (!fits && !asked) {\n'
        '\t\t\tuint32_t req_len = (g == &glink && channel == &g->channel[CHANNEL_FASTRPC] && length < 512u) ? 512u : length;\n'
        '\t\t\tchannel->request_answered = false;\n'
        '\t\t\tglink_say(g, GLINK_INTENT_REQUEST, channel->ours, req_len, NULL, 0);\n'
        '\t\t\tif (g == &glink && channel == &g->channel[CHANNEL_FASTRPC]) {\n'
        '\t\t\t\tredwood_tl("adsp-glink: CHANNEL_FASTRPC intent req %uB (ours=%u)\\n", req_len, channel->ours);\n'
        '\t\t\t}\n'
        '\t\t\tasked = true;\n'
        '\t\t}',
    )
    source = _replace_once(
        source,
        '\t\t\tqrtr_servers[found].node = control->words[2];\n'
        '\t\t\tqrtr_servers[found].port = control->words[3];\n'
        '\t\t}\n'
        '\t\tlck_mtx_unlock(&qrtr_srv_lock);\n'
        '\t\tbreak;',
        '\t\t\tqrtr_servers[found].node = control->words[2];\n'
        '\t\t\tqrtr_servers[found].port = control->words[3];\n'
        '\t\t}\n'
        '\t\tlck_mtx_unlock(&qrtr_srv_lock);\n'
        '\t\tif (control->words[0] == 400u && redwood_sensors_service_event != NULL) {\n'
        '\t\t\tredwood_sensors_service_event(true, control->words[2], control->words[3]);\n'
        '\t\t}\n'
        '\t\tbreak;',
    )
    source = _replace_once(
        source,
        '\t\tfor (unsigned i = 0; i < sizeof(qrtr_servers) / sizeof(qrtr_servers[0]); i++) {\n'
        '\t\t\tif (qrtr_servers[i].there && qrtr_servers[i].node == control->words[2] && qrtr_servers[i].port == control->words[3]) {\n'
        '\t\t\t\tqrtr_servers[i].there = false;\n'
        '\t\t\t}\n'
        '\t\t}\n'
        '\t\tlck_mtx_unlock(&qrtr_srv_lock);\n'
        '\t\tbreak;',
        '\t\tfor (unsigned i = 0; i < sizeof(qrtr_servers) / sizeof(qrtr_servers[0]); i++) {\n'
        '\t\t\tif (qrtr_servers[i].there && qrtr_servers[i].node == control->words[2] && qrtr_servers[i].port == control->words[3]) {\n'
        '\t\t\t\tqrtr_servers[i].there = false;\n'
        '\t\t\t}\n'
        '\t\t}\n'
        '\t\tlck_mtx_unlock(&qrtr_srv_lock);\n'
        '\t\tif (control->words[0] == 400u && redwood_sensors_service_event != NULL) {\n'
        '\t\t\tredwood_sensors_service_event(false, control->words[2], control->words[3]);\n'
        '\t\t}\n'
        '\t\tbreak;',
    )
    return source


def modem_lowdma_source(source):
    """Reserve a non-overlapping 16 MiB FastRPC window ([low+80M..low+96M) on 128M lowdma)
    by lowering Wi-Fi's lowdma ceiling from 96 MiB to 80 MiB while keeping modem DHMS+RMTFS
    floor at 96 MiB (and capping Wi-Fi to mb-16 when mpss_probe=0)."""
    source = _replace_once(
        source,
        '\tif (mode < 4U || mode > 6U) return mb;\n'
        '\tif (mb > 1024U) return 0;\n'
        '\tif (mode == 4U) return mb >= 53U ? mb - 5U : 0;\n'
        '\tif (mb < 96U) return 0;\n'
        '\treturn mb >= 120U ? 96U : 80U;',
        '\tuint32_t fastrpc_en = 1U;\n'
        '\t(void)PE_parse_boot_argn("dada_fastrpc", &fastrpc_en, sizeof(fastrpc_en));\n'
        '\tif (mb > 1024U) return 0;\n'
        '\tif (mode < 4U || mode > 6U) return (fastrpc_en && mb >= 96U) ? mb - 16U : mb;\n'
        '\tif (mode == 4U) return mb >= (fastrpc_en ? 69U : 53U) ? mb - (fastrpc_en ? 21U : 5U) : 0;\n'
        '\tif (mb < 96U) return 0;\n'
        '\tif (fastrpc_en && mb >= 120U) return 80U; /* leaves [80..96M) for ADSP FastRPC */\n'
        '\treturn mb >= 120U ? 96U : 80U;',
    )
    # Keep modem DHMS safe_floor at 96 MiB on lowdma_mb >= 120 so DHMS never overlaps [80..96M).
    source = _replace_once(
        source,
        '\t\tuint64_t ceiling = d96f_wifi_ceiling_mb(lowdma_mb);\n'
        '\t\tif (ceiling == 0 || ceiling >= lowdma_mb) return false;\n'
        '\t\tsafe_floor = lowdma + (ceiling << 20);',
        '\t\tuint64_t ceiling = d96f_wifi_ceiling_mb(lowdma_mb);\n'
        '\t\tif (ceiling == 0 || ceiling >= lowdma_mb) return false;\n'
        '\t\tuint32_t fastrpc_en = 1U;\n'
        '\t\t(void)PE_parse_boot_argn("dada_fastrpc", &fastrpc_en, sizeof(fastrpc_en));\n'
        '\t\tif (fastrpc_en && lowdma_mb >= 120U && ceiling < 96U) ceiling = 96U;\n'
        '\t\tsafe_floor = lowdma + (ceiling << 20);',
    )
    return source


def bsd_init_source(source):
    """Start /dev/annibale-sensors + DadaSPU + FastRPC sensorspd after devfs_kernel_mount()."""
    source = _replace_once(
        source,
        '#include <kern/sched_hygiene.h>\n',
        '#include <kern/sched_hygiene.h>\nextern void dada_sensors_init(void);\n',
    )
    return _replace_once(
        source,
        '\t\tredwood_audio_init();           /* /dev/redwood-audio */\n',
        '\t\tredwood_audio_init();           /* /dev/redwood-audio */\n'
        '\t\tdada_sensors_init();            /* /dev/annibale-sensors + DadaSPU + FastRPC */\n',
    )


def loader_return_source(source):
    """Quiesce ADSP SSC QRTR/FastRPC SMMU routes on loader return."""
    source = _replace_once(
        source,
        'extern void redwood_torch_quiesce(void);',
        'extern void redwood_torch_quiesce(void);\nextern void dada_sensors_quiesce(void);',
    )
    return _replace_once(
        source,
        '\tredwood_torch_quiesce();        /* the flashlight off, if it was lit */\n',
        '\tredwood_torch_quiesce();        /* the flashlight off, if it was lit */\n'
        '\tdada_sensors_quiesce();         /* ADSP SSC QRTR & FastRPC SMMU teardown */\n',
    )


def prepare_and_compile(xnu, objects, work, environment):
    """Stage patched IORegistryEntry.h, compile IORegistryEntry.cpo replacement,
    DadaSPU.cpo, dada_adsp_fastrpc.o, and dada_sensors.o.

    Returns (replacements_map, extra_objects_list):
      - replacements_map: {old_obj_path_str: new_obj_path_str}
      - extra_objects_list: [new_obj_path_str, ...] to append to link.filelist
    """
    # 1. Stage patched IOKit/IORegistryEntry.h so -I<hdr_root> overrides stock header
    hdr_root = work / 'hdr'
    ioreg_h = hdr_root / 'IOKit/IORegistryEntry.h'
    ioreg_h.parent.mkdir(parents=True, exist_ok=True)
    orig_h = (xnu / IOREG_H_PATH).read_bytes()
    if sha256(orig_h).hexdigest() != IOREG_H_SHA:
        raise ValueError(f'Unexpected revision of {IOREG_H_PATH}')
    ioreg_h.write_text(ioreg_header_source(orig_h.decode('utf-8')), encoding='utf-8')

    # Stage Dada headers & sources
    for name in ('dada_sensors.h', 'DadaSPU.cpp', 'dada_adsp_fastrpc.c', 'dada_sensors.c'):
        shutil.copy2(HERE / name, work / name)

    # 2. Recompile IORegistryEntry.cpp with setRegistryEntryID()
    orig_cpp = (xnu / IOREG_CPP_PATH).read_bytes()
    if sha256(orig_cpp).hexdigest() != IOREG_CPP_SHA:
        raise ValueError(f'Unexpected revision of {IOREG_CPP_PATH}')
    ioreg_old = objects / 'iokit/DEVELOPMENT/IORegistryEntry.cpo'
    ioreg_rec = json.loads(ioreg_old.with_suffix('.cpo.json').read_text().strip().removesuffix(','))
    ioreg_src = work / 'IORegistryEntry.cpp'
    ioreg_src.write_text(ioreg_cpp_source(orig_cpp.decode('utf-8')), encoding='utf-8')
    ioreg_new = work / 'IORegistryEntry.cpo'
    args = list(ioreg_rec['arguments'])
    args[args.index(ioreg_rec['file'])] = str(ioreg_src)
    args[args.index('-o') + 1] = str(ioreg_new)
    args = [args[0], '-I', str(hdr_root), *args[1:], '-iquote', str((xnu / IOREG_CPP_PATH).parent)]
    subprocess.run(args, cwd=ioreg_rec['directory'], env=environment, check=True)

    # 3. Compile DadaSPU.cpp using cached RedwoodBattery.cpo.json flags
    spu_rec = json.loads(
        (objects / 'iokit/DEVELOPMENT/RedwoodBattery.cpo.json').read_text().strip().removesuffix(',')
    )
    spu_obj = work / 'DadaSPU.cpo'
    args = list(spu_rec['arguments'])
    args[args.index(spu_rec['file'])] = str(work / 'DadaSPU.cpp')
    args[args.index('-o') + 1] = str(spu_obj)
    args = [args[0], '-I', str(hdr_root), *args[1:], '-iquote', str(work)]
    subprocess.run(args, cwd=spu_rec['directory'], env=environment, check=True)

    # 4. Compile dada_adsp_fastrpc.c and dada_sensors.c using cached redwood_adsp.o.json flags
    c_rec = json.loads(
        (objects / 'bsd/DEVELOPMENT/redwood_adsp.o.json').read_text().strip().removesuffix(',')
    )
    extra_objs = [str(spu_obj)]
    for cname in ('dada_adsp_fastrpc.c', 'dada_sensors.c'):
        obj = work / Path(cname).with_suffix('.o').name
        args = list(c_rec['arguments'])
        args[args.index(c_rec['file'])] = str(work / cname)
        args[args.index('-o') + 1] = str(obj)
        args.extend(('-iquote', str(work), '-iquote', str(xnu / 'bsd/dev')))
        subprocess.run(args, cwd=c_rec['directory'], env=environment, check=True)
        extra_objs.append(str(obj))

    return {str(ioreg_old): str(ioreg_new)}, extra_objs
