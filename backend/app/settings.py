"""Application settings, read once from the environment and an optional .env."""

from pydantic import Field
from pydantic_settings import BaseSettings, SettingsConfigDict


class Settings(BaseSettings):
    model_config = SettingsConfigDict(
        env_file=".env",
        env_file_encoding="utf-8",
        extra="ignore",
    )

    backend_token: str
    ha_url: str = ""
    ha_token: str = Field(default="", validation_alias="HASS_TOKEN")
    cam_url: str = ""
    cam_user: str = ""
    cam_password: str = ""
    macmon_url: str = ""
    ai_url: str = ""
    ai_key: str = ""
    ai_model: str = ""
    ai_db_path: str = "/data/ai.sqlite3"
    panel_base_url: str = ""
    panel_token: str = ""
    ca_certfile: str = ""
    weather_lat: float = 32.1663
    weather_lon: float = 34.8433
    weather_label: str = "HERZLIYA"
    weather_tz: str = "Asia/Jerusalem"
    monitor_tz: str = "Asia/Jerusalem"


settings = Settings()
