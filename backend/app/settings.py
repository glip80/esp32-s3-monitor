"""Application settings, read once from the environment and an optional .env."""

from pydantic import Field, field_validator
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
    ai_persona: str = "Pixl, the face on a 7-inch home instrument panel"
    ai_max_tokens: int = Field(default=120, ge=1)
    ai_temperature: float = Field(default=0.7, ge=0.0, le=2.0)
    panel_base_url: str = ""
    panel_token: str = ""
    ca_certfile: str = ""
    weather_enabled: bool = True
    weather_lat: float = 32.1663
    weather_lon: float = 34.8433
    weather_label: str = "HERZLIYA"
    weather_tz: str = "Asia/Jerusalem"
    monitor_tz: str = "Asia/Jerusalem"

    @field_validator("backend_token")
    @classmethod
    def _backend_token_must_be_plain_ascii(cls, value: str) -> str:
        token = value.strip()
        if not token:
            raise ValueError("BACKEND_TOKEN must be a non-empty token")
        if not token.isascii():
            raise ValueError("BACKEND_TOKEN must be ASCII")
        if any(character.isspace() for character in token):
            raise ValueError("BACKEND_TOKEN must not contain whitespace")
        return token


settings = Settings()
