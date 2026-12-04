from pydantic import BaseModel, Field, field_validator

# bcrypt reads at most this many bytes of a password.
BCRYPT_MAX_BYTES = 72


class RegisterRequest(BaseModel):
    username: str = Field(min_length=3, max_length=64)
    password: str = Field(min_length=6, max_length=128)

    @field_validator("password")
    @classmethod
    def _fits_bcrypt(cls, v: str) -> str:
        if len(v.encode("utf-8")) > BCRYPT_MAX_BYTES:
            raise ValueError(f"password must be at most {BCRYPT_MAX_BYTES} bytes in UTF-8")
        return v


class LoginRequest(BaseModel):
    username: str
    password: str


class PortalLoginRequest(BaseModel):
    """Username-only login for callers behind a trusted upstream portal.

    Only accepted when PORTAL_AUTH_ENABLED=true. Username rules match register.
    """
    username: str = Field(min_length=3, max_length=64)


class TokenResponse(BaseModel):
    access_token: str
    token_type: str = "bearer"
