#include "symra/rational.hpp"

#include <stdexcept>

namespace symra {

Rational::Rational(int64_t value) : numerator_(value), denominator_(1) {}

Rational::Rational(const BigInt& value)
    : numerator_(value), denominator_(1) {}

Rational::Rational(BigInt numerator, BigInt denominator)
    : numerator_(std::move(numerator)), denominator_(std::move(denominator)) {
    if (denominator_.is_zero()) {
        throw std::domain_error("rational denominator is zero");
    }
    normalize();
}

void Rational::normalize() {
    if (numerator_.is_zero()) {
        denominator_ = BigInt(1);
        return;
    }
    if (denominator_.is_negative()) {
        numerator_ = -numerator_;
        denominator_ = -denominator_;
    }
    BigInt divisor = BigInt::gcd(numerator_, denominator_);
    if (!divisor.is_zero() && divisor != BigInt(1)) {
        auto num_div = BigInt::divmod(numerator_, divisor);
        auto den_div = BigInt::divmod(denominator_, divisor);
        numerator_ = std::move(num_div.first);
        denominator_ = std::move(den_div.first);
    }
}

Rational Rational::parse(std::string_view text) {
    std::size_t begin = 0;
    while (begin < text.size() &&
           (text[begin] == ' ' || text[begin] == '\t' || text[begin] == '\n' ||
            text[begin] == '\r')) {
        ++begin;
    }
    std::size_t end = text.size();
    while (end > begin && (text[end - 1] == ' ' || text[end - 1] == '\t' ||
                           text[end - 1] == '\n' || text[end - 1] == '\r')) {
        --end;
    }
    if (begin == end) {
        throw std::invalid_argument("empty rational literal");
    }
    std::string_view body = text.substr(begin, end - begin);
    const std::size_t slash = body.find('/');
    if (slash != std::string_view::npos) {
        if (body.find('/', slash + 1) != std::string_view::npos) {
            throw std::invalid_argument("invalid rational literal");
        }
        BigInt numerator = BigInt::parse(body.substr(0, slash));
        BigInt denominator = BigInt::parse(body.substr(slash + 1));
        return Rational(std::move(numerator), std::move(denominator));
    }
    const std::size_t dot = body.find('.');
    if (dot != std::string_view::npos) {
        if (body.find('.', dot + 1) != std::string_view::npos) {
            throw std::invalid_argument("invalid rational literal");
        }
        bool negative = false;
        std::size_t pos = 0;
        if (body[pos] == '+' || body[pos] == '-') {
            negative = body[pos] == '-';
            ++pos;
        }
        const std::size_t local_dot = dot - pos;
        (void)local_dot;
        std::string digits;
        digits.reserve(body.size());
        for (std::size_t i = pos; i < body.size(); ++i) {
            if (i == dot) {
                continue;
            }
            if (body[i] < '0' || body[i] > '9') {
                throw std::invalid_argument("invalid rational literal");
            }
            digits.push_back(body[i]);
        }
        if (digits.empty()) {
            throw std::invalid_argument("invalid rational literal");
        }
        BigInt numerator = BigInt::parse(digits);
        BigInt denominator(1);
        for (std::size_t i = dot + 1; i < body.size(); ++i) {
            denominator = denominator.mul_u64(10);
        }
        if (negative) {
            numerator = -numerator;
        }
        return Rational(std::move(numerator), std::move(denominator));
    }
    return Rational(BigInt::parse(body), BigInt(1));
}

std::string Rational::to_string() const {
    if (denominator_ == BigInt(1)) {
        return numerator_.to_string();
    }
    return numerator_.to_string() + "/" + denominator_.to_string();
}

Rational Rational::operator-() const {
    Rational out;
    out.numerator_ = -numerator_;
    out.denominator_ = denominator_;
    return out;
}

Rational Rational::abs() const {
    Rational out = *this;
    if (out.numerator_.is_negative()) {
        out.numerator_ = -out.numerator_;
    }
    return out;
}

Rational& Rational::operator+=(const Rational& other) {
    if (other.numerator_.is_zero()) {
        return *this;
    }
    if (numerator_.is_zero()) {
        *this = other;
        return *this;
    }
    BigInt common = BigInt::gcd(denominator_, other.denominator_);
    BigInt left_scale = BigInt::divmod(other.denominator_, common).first;
    BigInt right_scale = BigInt::divmod(denominator_, common).first;
    BigInt numerator = numerator_ * left_scale + other.numerator_ * right_scale;
    BigInt denominator = denominator_ * left_scale;
    BigInt reduce = BigInt::gcd(numerator, denominator);
    if (reduce != BigInt(1)) {
        numerator = BigInt::divmod(numerator, reduce).first;
        denominator = BigInt::divmod(denominator, reduce).first;
    }
    numerator_ = std::move(numerator);
    denominator_ = std::move(denominator);
    normalize();
    return *this;
}

Rational& Rational::operator-=(const Rational& other) {
    return *this += (-other);
}

Rational& Rational::operator*=(const Rational& other) {
    if (numerator_.is_zero() || other.numerator_.is_zero()) {
        numerator_ = BigInt(0);
        denominator_ = BigInt(1);
        return *this;
    }
    BigInt gcd_left = BigInt::gcd(numerator_, other.denominator_);
    BigInt gcd_right = BigInt::gcd(other.numerator_, denominator_);
    BigInt left_num = BigInt::divmod(numerator_, gcd_left).first;
    BigInt left_den = BigInt::divmod(other.denominator_, gcd_left).first;
    BigInt right_num = BigInt::divmod(other.numerator_, gcd_right).first;
    BigInt right_den = BigInt::divmod(denominator_, gcd_right).first;
    numerator_ = left_num * right_num;
    denominator_ = left_den * right_den;
    normalize();
    return *this;
}

Rational& Rational::operator/=(const Rational& other) {
    if (other.numerator_.is_zero()) {
        throw std::domain_error("division by zero rational");
    }
    return *this *= Rational(other.denominator_, other.numerator_);
}

bool Rational::operator==(const Rational& other) const {
    return numerator_ == other.numerator_ && denominator_ == other.denominator_;
}

bool Rational::operator<(const Rational& other) const {
    return numerator_ * other.denominator_ < other.numerator_ * denominator_;
}

} // namespace symra
