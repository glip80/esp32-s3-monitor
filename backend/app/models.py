"""Pydantic models for the v1 wire contract.

These mirror ``contract/panel-state.v1.schema.json`` and
``contract/panel-mac.v1.schema.json`` field by field. The schemas are the
authority for the firmware; change both together.
"""

from typing import Literal

from pydantic import BaseModel, ConfigDict, Field

DeviceKind = Literal["load", "cover", "media", "climate", "sensor", "lock", "vacuum"]
NoticeSeverity = Literal["info", "warn", "error"]


class _ContractModel(BaseModel):
    model_config = ConfigDict(extra="forbid")


class WeatherSection(_ContractModel):
    # valid/online/age_s/rev are stamped by the document builder from the
    # section cache, never by a source, so they default to "never seen" here.
    valid: bool = False
    online: bool = False
    age_s: int | None = Field(default=None, ge=0)
    rev: int = Field(default=0, ge=0)
    temp_c: float
    tmax_c: float
    tmin_c: float
    humidity: int = Field(ge=0, le=100)
    wind_kmh: float = Field(ge=0)
    code: int
    hourly: list[float] = Field(min_length=24, max_length=24)
    label: str = Field(max_length=24)


class Device(_ContractModel):
    entity_id: str = Field(max_length=64)
    name: str = Field(max_length=40)
    kind: DeviceKind
    state: str = Field(max_length=20)
    active: bool
    available: bool


class DevicesSection(_ContractModel):
    valid: bool = False
    online: bool = False
    age_s: int | None = Field(default=None, ge=0)
    rev: int = Field(default=0, ge=0)
    total: int = Field(ge=0)
    active_total: int = Field(ge=0)
    items: list[Device] = Field(max_length=32)


class Camera(_ContractModel):
    id: str = Field(max_length=32)
    name: str = Field(max_length=40)
    online: bool
    recording: bool
    frame_seq: int = Field(ge=0)
    frame_age_s: int | None = Field(default=None, ge=0)


class CamerasSection(_ContractModel):
    valid: bool = False
    online: bool = False
    age_s: int | None = Field(default=None, ge=0)
    rev: int = Field(default=0, ge=0)
    items: list[Camera] = Field(max_length=6)


class Notice(_ContractModel):
    severity: NoticeSeverity
    text: str = Field(max_length=48)


class MacMem(_ContractModel):
    total_kb: int = Field(ge=0)
    used_kb: int = Field(ge=0)
    app_kb: int = Field(ge=0)
    cached_kb: int = Field(ge=0)
    wired_kb: int = Field(ge=0)
    compressed_kb: int = Field(ge=0)
    free_kb: int = Field(ge=0)
    swap_used_kb: int = Field(ge=0)
    swap_total_kb: int = Field(ge=0)
    pressure: int = Field(ge=0, le=100)


class MacDisk(_ContractModel):
    total_kb: int = Field(ge=0)
    free_kb: int = Field(ge=0)


class MacNet(_ContractModel):
    iface: str
    rx_bps: int = Field(ge=0)
    tx_bps: int = Field(ge=0)


class MacProc(_ContractModel):
    pid: int = Field(ge=0)
    name: str = Field(max_length=21)
    cpu: float = Field(ge=0)
    mem_kb: int = Field(ge=0)


class MacSection(_ContractModel):
    valid: bool = False
    online: bool = False
    age_s: int | None = Field(default=None, ge=0)
    rev: int = Field(default=0, ge=0)
    seq: int = Field(ge=0)
    host: str = Field(max_length=24)
    os: str = Field(max_length=20)
    uptime_s: int = Field(ge=0)
    load: list[float] = Field(min_length=3, max_length=3)
    cpu_pct: float = Field(ge=0, le=100)
    cores: list[float] = Field(max_length=16)
    core_mhz: list[int] = Field(max_length=16)
    p_count: int = Field(ge=0)
    gpu_pct: float = Field(ge=0, le=100)
    gpu_mhz: int = Field(ge=0)
    gpu_temp_c: float
    cpu_temp_c: float
    fan_rpm: int = Field(ge=0)
    pkg_w: float = Field(ge=0)
    mem: MacMem
    disk: MacDisk
    net: MacNet
    procs: list[MacProc] = Field(max_length=8)
    proc_total: int = Field(ge=0)


class StateDocument(_ContractModel):
    api: Literal[1] = 1
    boot_id: str = Field(min_length=1)
    rev: int = Field(default=0, ge=0)
    weather: WeatherSection
    devices: DevicesSection
    cameras: CamerasSection
    notices: list[Notice] = Field(max_length=3)


class MacDocument(_ContractModel):
    api: Literal[1] = 1
    boot_id: str = Field(min_length=1)
    rev: int = Field(default=0, ge=0)
    mac: MacSection
